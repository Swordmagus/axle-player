//! Shared button, menu, surface, slider, and icon style builders for GPUI controls.
//! Eliminates inline UI repetition across transport, menus, overlays, and library views.
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use std::{
    cell::Cell,
    sync::atomic::{AtomicBool, Ordering},
    time::{Duration, Instant},
};

use gpui::{
    AccessibleAction, Animation, AnimationExt, AnyElement, Context, Div, ElementId, MouseButton,
    Role, SharedString, Stateful, Window, WindowControlArea, div, prelude::*, px, rgb, rgba,
};

use crate::{
    Command, ICON_FAMILY, MediaApp, Menu,
    appearance::Palette,
    menu_bar,
};

// Dark playback surface in the pre-GPUI project's reference transport palette.
const VIDEO_OVERLAY: u32 = 0x1c1c1cb3;
pub(super) const INK: u32 = 0xffffff;

static SYSTEM_ICONS: AtomicBool = AtomicBool::new(false);

pub(crate) fn use_system_icons() {
    SYSTEM_ICONS.store(true, Ordering::Relaxed);
}

pub(crate) fn glyph(icon: &'static str, size: f32) -> Div {
    if SYSTEM_ICONS.load(Ordering::Relaxed) {
        return system_glyph(
            match icon {
                "\u{e30d}" => "\u{e8b1}",
                "\u{e93f}" => "\u{e8fd}",
                "\u{e940}" => "\u{e8d6}",
                "\u{ed3b}" => "\u{e90b}",
                "\u{f5b0}" => "\u{e768}",
                "\u{e62e}" => "\u{e769}",
                "\u{e622}" => "\u{e892}",
                "\u{e623}" => "\u{e893}",
                "\u{f5e7}" => "\u{e8ee}",
                other => other,
            },
            size,
        );
    }
    div().font_family(ICON_FAMILY).text_size(px(size)).child(icon)
}

pub(crate) fn system_glyph(icon: &'static str, size: f32) -> Div {
    div()
        .font_family("Segoe Fluent Icons")
        .text_size(px(size))
        .child(icon)
}

pub(crate) fn track_menu_anchor(
    button: Stateful<Div>,
    view: &MediaApp,
    menu: Menu,
) -> Stateful<Div> {
    let anchors = view.menu_anchors.clone();
    let active = view.menu_anchor() == Some(menu);
    button.relative().child(
        gpui::canvas(
            move |bounds, window, _| {
                let placed = (window.viewport_size(), bounds);
                let previous = anchors.borrow_mut().insert(menu, placed);
                if active && previous != Some(placed) {
                    window.request_animation_frame();
                }
            },
            |_, (), _, _| {},
        )
        .absolute()
        .inset_0(),
    )
}

pub(crate) fn menu_toggle(
    button: Stateful<Div>,
    view: &MediaApp,
    menu: Menu,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    [true, false].into_iter().fold(
        button.aria_expanded(view.menu_anchor() == Some(menu)),
        |button, expand| {
            let entity = cx.entity().downgrade();
            let action = if expand {
                AccessibleAction::Expand
            } else {
                AccessibleAction::Collapse
            };
            button.on_a11y_action(action, move |_, window, cx| {
                let _ = entity.update(cx, |view, cx| {
                    if (view.menu_anchor() == Some(menu)) != expand {
                        view.command(Command::ToggleMenu(menu), window, cx);
                    }
                });
            })
        },
    )
}

pub(super) fn submenu_toggle(
    row: Stateful<Div>,
    view: &MediaApp,
    menu: Menu,
    index: usize,
    generation: u64,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let expanded = view
        .menu_parents
        .iter()
        .any(|parent| parent.menu == menu && parent.row == index);
    [true, false]
        .into_iter()
        .fold(row.aria_expanded(expanded), |row, expand| {
            let entity = cx.entity().downgrade();
            let action = if expand {
                AccessibleAction::Expand
            } else {
                AccessibleAction::Collapse
            };
            row.on_a11y_action(action, move |_, window, cx| {
                let _ = entity.update(cx, |view, cx| {
                    if !view.menu_instance(menu, generation) {
                        return;
                    }
                    let parent = view
                        .menu_parents
                        .iter()
                        .position(|parent| parent.menu == menu && parent.row == index);
                    if expand && parent.is_none() {
                        view.activate_menu_item(menu, index, window, cx);
                    } else if let Some(parent) = parent.filter(|_| !expand) {
                        view.menu_parents.truncate(parent + 1);
                        view.back_menu();
                        view.sync_menu_focus(window, cx);
                        cx.notify();
                    }
                });
            })
        })
}

pub(super) fn flyout_surface(panel: Stateful<Div>, palette: Palette) -> Stateful<Div> {
    panel
        .rounded(px(8.0))
        .border_1()
        .border_color(rgba(palette.border))
        .bg(rgb(palette.popup))
        .shadow_lg()
}

pub(crate) fn player_mark(edge: f32) -> Div {
    div()
        .size(px(edge))
        .rounded_full()
        .flex_none()
        .flex()
        .items_center()
        .justify_center()
        .bg(gpui::linear_gradient(
            135.0,
            gpui::linear_color_stop(rgb(0xff8436), 0.0),
            gpui::linear_color_stop(rgb(0xa02eac), 1.0),
        ))
        .child(
            div()
                .size(px(edge * 0.82))
                .rounded_full()
                .bg(rgb(0x222129))
                .text_color(rgb(0xffffff))
                .flex()
                .items_center()
                .justify_center()
                .child(system_glyph("\u{e768}", edge * 0.44)),
        )
}

// The app's subset font has no U+E8BB. Draw both strokes with the same
// foreground used for the alert, including system contrast themes.
pub(super) fn dismiss_mark(ink: u32) -> impl IntoElement {
    gpui::canvas(
        |_, _, _| (),
        move |bounds, (), window, _| {
            let center = bounds.center();
            let r = px(4.75);
            let mut cross = gpui::PathBuilder::stroke(px(1.45));
            for dy in [r, -r] {
                cross.move_to(gpui::point(center.x - r, center.y - dy));
                cross.line_to(gpui::point(center.x + r, center.y + dy));
            }
            if let Ok(path) = cross.build() {
                window.paint_path(path, rgb(ink));
            } else {
                eprintln!("Could not create the error dismissal mark");
            }
        },
    )
    .size(px(14.0))
}

pub(crate) fn ui_button(
    id: impl Into<ElementId>,
    label: impl Into<SharedString>,
    command: Command,
    enabled: bool,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    button_impl(id, label, None, command, enabled, cx).when(enabled, |item| {
        item.hover(|style| style.bg(rgba(0xffffff0f)))
            .active(|style| style.bg(rgba(0xffffff0a)))
    })
}

/// Generation-bound button builder (A01): captures the active media generation
/// so stale transport callbacks (including PlayPause) can never mutate new media.
pub(crate) fn session_ui_button(
    id: impl Into<ElementId>,
    label: impl Into<SharedString>,
    generation: u64,
    command: Command,
    enabled: bool,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    button_impl(id, label, Some(generation), command, enabled, cx).when(enabled, |item| {
        item.hover(|style| style.bg(rgba(0xffffff0f)))
            .active(|style| style.bg(rgba(0xffffff0a)))
    })
}

pub(crate) fn menu_control(
    id: impl Into<ElementId>,
    label: impl Into<SharedString>,
    command: Command,
    view: &MediaApp,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let palette = view.palette();
    let material = menu_bar::Material::for_view(view, palette);
    let expanded =
        matches!(command, Command::ToggleMenu(group) if view.menu_anchor() == Some(group));
    if palette.high_contrast {
        return button(id, label, command, true, cx)
            .when(expanded, |control| {
                control
                    .bg(material.hover)
                    .text_color(rgb(palette.accent_ink))
            })
            .hover(move |style| {
                style
                    .bg(material.hover)
                    .text_color(rgb(palette.accent_ink))
            })
            .active(move |style| {
                style
                    .bg(material.hover)
                    .text_color(rgb(palette.accent_ink))
            })
            .focus_visible(move |style| {
                style.border_1().border_color(rgb(if expanded {
                    palette.accent_ink
                } else {
                    palette.text
                }))
            });
    }
    button(id, label, command, true, cx)
        .when(expanded, |control| control.bg(material.hover))
        .hover(move |style| style.bg(material.hover))
        .active(move |style| style.bg(material.divider))
        .focus_visible(move |style| style.border_1().border_color(rgb(palette.text)))
}

pub(crate) fn button(
    id: impl Into<ElementId>,
    label: impl Into<SharedString>,
    command: Command,
    enabled: bool,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    button_impl(id, label, None, command, enabled, cx)
}

pub(crate) fn session_button(
    id: impl Into<ElementId>,
    label: impl Into<SharedString>,
    generation: u64,
    command: Command,
    enabled: bool,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    button_impl(id, label, Some(generation), command, enabled, cx)
}

fn button_impl(
    id: impl Into<ElementId>,
    label: impl Into<SharedString>,
    origin_generation: Option<u64>,
    command: Command,
    enabled: bool,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let label = label.into();
    let item = div()
        .id(id)
        .role(Role::Button)
        .aria_label(label)
        .h(px(32.0))
        .rounded(px(4.0))
        .flex()
        .items_center()
        .justify_center();
    if !enabled {
        return item.aria_disabled().opacity(0.38);
    }
    let view = cx.weak_entity();
    item.focusable()
        .tab_stop(true)
        .cursor_pointer()
        .focus_visible(|style| style.border_1().border_color(rgb(INK)))
        .on_click(cx.listener(move |view, _, window, cx| {
            if !view.now_playing
                || view.chrome.interactive()
                || matches!(
                    command,
                    Command::MenuItem(..) | Command::DismissError | Command::Media(..)
                )
            {
                view.dispatch_command(origin_generation, command, window, cx);
            }
        }))
        .on_a11y_action(AccessibleAction::Click, move |_, window, cx| {
            let _ = view.update(cx, |view, cx| {
                view.dispatch_command(origin_generation, command, window, cx)
            });
        })
        .on_key_down(
            cx.listener(move |view, event: &gpui::KeyDownEvent, window, cx| {
                if matches!(event.keystroke.key.as_str(), "enter" | "space") && !event.is_held {
                    cx.stop_propagation();
                    view.dispatch_command(origin_generation, command, window, cx);
                }
            }),
        )
}

pub(super) fn icon_button(
    id: &'static str,
    label: &'static str,
    icon: &'static str,
    command: Command,
    enabled: bool,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    div()
        .id(id)
        .w(px(44.0))
        .h(px(44.0))
        .flex_none()
        .flex()
        .items_center()
        .justify_center()
        .child(
            ui_button("button", label, command, enabled, cx)
                .size(px(36.0))
                .rounded_full()
                .child(glyph(icon, 16.0)),
        )
}

pub(super) fn session_icon_button(
    id: &'static str,
    label: &'static str,
    icon: &'static str,
    generation: u64,
    command: Command,
    enabled: bool,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    div()
        .id(id)
        .w(px(44.0))
        .h(px(44.0))
        .flex_none()
        .flex()
        .items_center()
        .justify_center()
        .child(
            session_ui_button("button", label, generation, command, enabled, cx)
                .size(px(36.0))
                .rounded_full()
                .child(glyph(icon, 16.0)),
        )
}

pub(super) fn caption_button(
    label: &'static str,
    icon: &'static str,
    area: WindowControlArea,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    div()
        .id(label)
        .role(Role::Button)
        .aria_label(label)
        .h_full()
        .w(px(46.0))
        .flex_none()
        .flex()
        .items_center()
        .justify_center()
        .window_control_area(area)
        .on_mouse_down(
            MouseButton::Left,
            cx.listener(|view, _, window, cx| {
                // The native caption command owns the press and release. End the
                // menu session before Windows can move its owner underneath it.
                view.dismiss_window_menu(window, cx);
            }),
        )
        .hover(move |style| {
            style.bg(rgba(if area == WindowControlArea::Close {
                0xc42b1cff
            } else {
                0xffffff14
            }))
        })
        .child(system_glyph(icon, 10.0))
}

pub(crate) fn chrome_fill(view: &MediaApp, fullscreen: bool) -> gpui::Rgba {
    let palette = view.palette();
    if palette.high_contrast {
        return rgb(palette.chrome);
    }
    if view.now_playing && !view.mini_player(fullscreen) && view.state.video_source().is_some() {
        if gpui_windows::uses_linear_composition(view.hwnd) {
            // The 183 s playback matte is 2.511 nits over black at 240-nit white.
            // Keep the 70% scrim so the picture underneath still shows through.
            gpui::Rgba {
                r: 0.12787,
                g: 0.12787,
                b: 0.12787,
                a: 179.0 / 255.0,
            }
        } else {
            rgba(VIDEO_OVERLAY)
        }
    } else {
        rgb(palette.chrome)
    }
}

pub(super) fn dark_linear_transport(view: &MediaApp, palette: Palette) -> bool {
    !palette.light && !palette.high_contrast && gpui_windows::uses_linear_composition(view.hwnd)
}

pub(super) fn slider_track(view: &MediaApp, enabled: bool) -> gpui::Rgba {
    let palette = view.palette();
    if dark_linear_transport(view, palette) {
        // Original 257 s rail over a black band and the brighter dialog.
        // Fit in linear light to preserve the picture beneath the rail.
        return if enabled {
            rgba(0xf7f7f759)
        } else {
            rgb(0x5b5e61)
        };
    }
    rgba(match (palette.light, enabled) {
        (true, true) => 0x00000072,
        (true, false) => 0x00000051,
        (false, true) => 0xffffff8b,
        (false, false) => 0xffffff3f,
    })
}

pub(crate) fn owns_mouse_capture(hwnd: usize) -> bool {
    media_player_client::windows_input::owns_mouse_capture(hwnd)
}

#[derive(Clone, Copy)]
struct ThumbTransition {
    start: Instant,
    from: f32,
    to: f32,
    seconds: f32,
}

impl ThumbTransition {
    fn sample(self, now: Instant) -> (f32, bool) {
        let t = (now.duration_since(self.start).as_secs_f32() / self.seconds).min(1.0);
        // ControlFastOutSlowInKeySpline (0, 0, 0, 1).
        let u = t.cbrt();
        (
            self.from + (self.to - self.from) * u * u * (3.0 - 2.0 * u),
            t < 1.0,
        )
    }
}

#[derive(Default)]
pub(crate) struct ThumbMotion {
    hovered: bool,
    transition: Cell<Option<ThumbTransition>>,
}

pub(super) fn slider_thumb(
    view: &MediaApp,
    index: usize,
    center: f32,
    enabled: bool,
    pressed: bool,
    window: &Window,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let palette = view.palette();
    let volume_zest_hdr = index == 1
        && enabled
        && !view.appearance.system_accent
        && dark_linear_transport(view, palette);
    let motion = &view.thumb_motion[index];
    let (target, seconds) = if !enabled {
        (14.0, 0.167)
    } else if pressed {
        // The volume face retains its resting diameter across the recorded drag.
        (if volume_zest_hdr { 10.32 } else { 8.52 }, 0.250)
    } else if motion.hovered {
        (14.0, 0.250)
    } else {
        (10.32, 0.167)
    };
    let now = Instant::now();
    let previous = motion.transition.get();
    let transition = previous
        .filter(|s| s.to == target && !cx.reduce_motion())
        .unwrap_or_else(|| {
            let from = if cx.reduce_motion() {
                target
            } else {
                previous.map_or(target, |s| s.sample(now).0)
            };
            let next = ThumbTransition {
                start: now,
                from,
                to: target,
                seconds,
            };
            motion.transition.set(Some(next));
            next
        });
    let (diameter, animating) = transition.sample(now);
    if animating && transition.from != transition.to {
        window.request_animation_frame();
    }
    let fill = if !enabled && dark_linear_transport(view, palette) {
        0x575958ff
    } else if !enabled {
        if palette.light {
            0x00000037
        } else {
            0xffffff28
        }
    } else {
        (palette.accent << 8)
            | if pressed {
                0xcc
            } else if motion.hovered {
                0xe6
            } else {
                0xff
            }
    };
    let dot = div().size(px(diameter)).rounded_full().bg(rgba(fill));
    let dot = if volume_zest_hdr && !pressed {
        dot.id("volume-thumb-face")
            // Recorded hovered knob at 180.60 s: 84.25 nits over its dark ring.
            .group_hover("volume-slider", |style| {
                style.bg(rgba((palette.accent << 8) | 0xec))
            })
            .into_any_element()
    } else {
        dot.into_any_element()
    };
    div()
        .id("slider-thumb")
        .absolute()
        .top(px(6.0))
        .left(px(center - 10.0))
        .size(px(20.0))
        .rounded_full()
        .bg(rgb(if palette.light { 0xffffff } else { 0x454545 }))
        .flex()
        .items_center()
        .justify_center()
        .child(dot)
        .when(enabled, |thumb| {
            thumb.on_hover(cx.listener(move |view, over: &bool, _, cx| {
                view.thumb_motion[index].hovered = *over;
                cx.notify();
            }))
        })
}

pub(super) fn fade_in(
    panel: Stateful<Div>,
    id: impl Into<ElementId>,
    cx: &Context<MediaApp>,
) -> AnyElement {
    if cx.reduce_motion() {
        return panel.into_any_element();
    }
    panel
        .with_animation(
            id,
            Animation::new(Duration::from_millis(140))
                .with_easing(|time| 1.0 - (1.0 - time).powi(3)),
            |panel, progress| panel.opacity(0.35 + progress * 0.65),
        )
        .into_any_element()
}

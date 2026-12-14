use std::{
    cell::Cell,
    rc::Rc,
    sync::{Arc, OnceLock},
    time::{Duration, Instant},
};

use gpui::{
    AccessibleAction, Animation, AnimationExt, AnyElement, Bounds, Context, Div, ElementId, FontWeight,
    MouseButton, RenderImage, Role, SharedString, Stateful, TextAlign, Window, WindowControlArea,
    div, img, point, prelude::*, px, rgb, rgba, size,
};

use crate::{
    Command, Entry, EntryKind, EqualizerPanel, ICON_FAMILY, MediaApp, Menu, Page, Repeat,
    TITLE_HEIGHT,
    appearance::{CaptionStyle, Palette},
    library::Sort,
    library_ui, media_extension, media_title, menu_bar,
    playback::{
        Action, Capability, DelayTarget, DiscAction, Engine, LoopAction, Navigation,
        NavigationKind, RingPalette, TransportLayout,
    },
};

// Dark playback surface in the pre-GPUI project's reference transport palette.
const VIDEO_OVERLAY: u32 = 0x1c1c1cb3;
const INK: u32 = 0xffffff;
const TRANSPORT_HIDE_OFFSET: f32 = 104.0;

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

fn submenu_toggle(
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

fn flyout_surface(panel: Stateful<Div>, palette: Palette) -> Stateful<Div> {
    panel
        .rounded(px(8.0))
        .border_1()
        .border_color(rgba(palette.border))
        .bg(rgb(palette.popup))
        .shadow_lg()
}

fn player_mark(edge: f32) -> Div {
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

static SYSTEM_ICONS: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

pub(crate) fn use_system_icons() {
    SYSTEM_ICONS.store(true, std::sync::atomic::Ordering::Relaxed);
}

pub(crate) fn glyph(icon: &'static str, size: f32) -> Div {
    if SYSTEM_ICONS.load(std::sync::atomic::Ordering::Relaxed) {
        return system_glyph(match icon {
            "\u{e30d}" => "\u{e8b1}", "\u{e93f}" => "\u{e8fd}", "\u{e940}" => "\u{e8d6}",
            "\u{ed3b}" => "\u{e90b}", "\u{f5b0}" => "\u{e768}", "\u{e62e}" => "\u{e769}",
            "\u{e622}" => "\u{e892}", "\u{e623}" => "\u{e893}", "\u{f5e7}" => "\u{e8ee}",
            other => other,
        }, size);
    }
    div()
        .font_family(ICON_FAMILY)
        .text_size(px(size))
        .child(icon)
}

pub(crate) fn system_glyph(icon: &'static str, size: f32) -> Div {
    div()
        .font_family("Segoe Fluent Icons")
        .text_size(px(size))
        .child(icon)
}

// The app's subset font has no U+E8BB. Draw both strokes with the same
// foreground used for the alert, including system contrast themes.
fn dismiss_mark(ink: u32) -> impl IntoElement {
    gpui::canvas(|_, _, _| (), move |bounds, (), window, _| {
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
    }).size(px(14.0))
}

pub(crate) fn ui_button(
    id: impl Into<gpui::ElementId>,
    label: impl Into<SharedString>,
    command: Command,
    enabled: bool,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    button(id, label, command, enabled, cx).when(enabled, |item| {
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
    let expanded = matches!(command, Command::ToggleMenu(group) if view.menu_anchor() == Some(group));
    if palette.high_contrast {
        return button(id, label, command, true, cx)
            .when(expanded, |control| control.bg(material.hover).text_color(rgb(palette.accent_ink)))
            .hover(move |style| style.bg(material.hover).text_color(rgb(palette.accent_ink)))
            .active(move |style| style.bg(material.hover).text_color(rgb(palette.accent_ink)))
            .focus_visible(move |style| style.border_1().border_color(rgb(if expanded { palette.accent_ink } else { palette.text })));
    }
    button(id, label, command, true, cx)
        .when(expanded, |control| control.bg(material.hover))
        .hover(move |style| style.bg(material.hover))
        .active(move |style| style.bg(material.divider))
        .focus_visible(move |style| style.border_1().border_color(rgb(palette.text)))
}

pub(crate) fn button(
    id: impl Into<gpui::ElementId>,
    label: impl Into<SharedString>,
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
            if !view.now_playing || view.chrome.interactive()
                || matches!(command, Command::MenuItem(..) | Command::DismissError | Command::Media(..)) {
                view.command(command, window, cx);
            }
        }))
        .on_a11y_action(AccessibleAction::Click, move |_, window, cx| {
            let _ = view.update(cx, |view, cx| view.command(command, window, cx));
        })
        .on_key_down(
            cx.listener(move |view, event: &gpui::KeyDownEvent, window, cx| {
                if matches!(event.keystroke.key.as_str(), "enter" | "space") && !event.is_held {
                    cx.stop_propagation();
                    view.command(command, window, cx);
                }
            }),
        )
}

fn icon_button(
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

fn caption_button(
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
        .on_mouse_down(MouseButton::Left, cx.listener(|view, _, window, cx| {
            // The native caption command owns the press and release. End the
            // menu session before Windows can move its owner underneath it.
            view.dismiss_window_menu(window, cx);
        }))
        .hover(move |style| {
            style.bg(rgba(if area == WindowControlArea::Close {
                0xc42b1cff
            } else {
                0xffffff14
            }))
        })
        .child(system_glyph(icon, 10.0))
}

pub(super) fn chrome_fill(view: &MediaApp, fullscreen: bool) -> gpui::Rgba {
    let palette = view.palette();
    if palette.high_contrast {
        return rgb(palette.chrome);
    }
    if view.now_playing && !view.mini_player(fullscreen) && view.state.video_source().is_some() {
        if gpui_windows::uses_linear_composition(view.hwnd) {
            // The 183 s playback matte is 2.511 nits over black at 240-nit white.
            // Keep the 70% scrim so the picture underneath still shows through.
            gpui::Rgba { r: 0.12787, g: 0.12787, b: 0.12787, a: 179.0 / 255.0 }
        } else {
            rgba(VIDEO_OVERLAY)
        }
    } else {
        rgb(palette.chrome)
    }
}

fn titlebar(view: &MediaApp, window: &Window, cx: &Context<MediaApp>) -> Stateful<Div> {
    let playback = view.now_playing;
    let expanded = view.expanded_menu_bar(window);
    let opacity = if playback && window.is_fullscreen() { view.overlay.title } else { view.chrome.opacity };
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
                .when(playback, |identity| identity.flex_none().w(px(120.0)).whitespace_nowrap())
                .window_control_area(WindowControlArea::Drag)
                .child(if view.options.app_icon {
                    img(view.options.assets.join("MediaPlayerAppList.png")).size(px(24.0)).into_any_element()
                } else { player_mark(18.0).into_any_element() })
                .child(div().when(playback, |name| name.relative().top(px(1.0))).child("Media Player")),
        )
        .when(playback, |bar| {
            let palette = view.palette();
            let divider = if palette.high_contrast {
                rgb(palette.text)
            } else if !palette.light && gpui_windows::uses_linear_composition(view.hwnd) {
                // Normalized to 240-nit UI white, the reference divider is sRGB 39 over 20.
                gpui::Rgba { r: 1.0, g: 1.0, b: 1.0, a: 0.0191 }
            } else {
                rgba(palette.border)
            };
            bar.child(div().flex_none().w(px(1.0)).h(px(16.0)).mr(px(7.0)).bg(divider))
                .when(expanded, |bar| bar.child(menu_bar::render(view, window, cx)))
                .when(!expanded, |bar| bar.child(menu_bar::compact_button(view, cx)))
        })
        .child(
            div()
                .h_full()
                .flex_1()
                .window_control_area(WindowControlArea::Drag),
        )
        .when(window.is_fullscreen(), |bar| {
            bar.child(ui_button("leave-fullscreen-top", "Restore window", Command::Fullscreen, true, cx)
                .w(px(46.0)).child(glyph("\u{e73f}", 12.0)))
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

pub(crate) fn clock(seconds: f64) -> String {
    let seconds = seconds.max(0.0) as u64;
    format!(
        "{}:{:02}:{:02}",
        seconds / 3600,
        seconds / 60 % 60,
        seconds % 60
    )
}

// Shared by both horizontal sliders. The thumb stays inside the track at the
// endpoints. Hit testing uses the same travel distance as the filled track.
fn thumb_center(width: f32, fraction: f32) -> f32 {
    width.min(20.0) / 2.0 + fraction.clamp(0.0, 1.0) * (width - 20.0).max(0.0)
}

fn slider_fraction(width: f32, x: f32) -> f32 {
    ((x - width.min(20.0) / 2.0) / (width - 20.0).max(1.0)).clamp(0.0, 1.0)
}

pub(super) fn owns_mouse_capture(hwnd: usize) -> bool {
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
        (self.from + (self.to - self.from) * u * u * (3.0 - 2.0 * u), t < 1.0)
    }
}

#[derive(Default)]
pub(crate) struct ThumbMotion {
    hovered: bool,
    transition: Cell<Option<ThumbTransition>>,
}

fn slider_thumb(
    view: &MediaApp, index: usize, center: f32, enabled: bool, pressed: bool,
    window: &Window, cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let palette = view.palette();
    let volume_zest_hdr = index == 1 && enabled && !view.appearance.system_accent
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
    let transition = previous.filter(|s| s.to == target && !cx.reduce_motion()).unwrap_or_else(|| {
        let from = if cx.reduce_motion() { target } else { previous.map_or(target, |s| s.sample(now).0) };
        let next = ThumbTransition { start: now, from, to: target, seconds };
        motion.transition.set(Some(next));
        next
    });
    let (diameter, animating) = transition.sample(now);
    if animating && transition.from != transition.to { window.request_animation_frame(); }
    let fill = if !enabled && dark_linear_transport(view, palette) {
        0x575958ff
    } else if !enabled {
        if palette.light { 0x00000037 } else { 0xffffff28 }
    } else {
        (palette.accent << 8) | if pressed { 0xcc } else if motion.hovered { 0xe6 } else { 0xff }
    };
    let dot = div().size(px(diameter)).rounded_full().bg(rgba(fill));
    let dot = if volume_zest_hdr && !pressed {
        dot.id("volume-thumb-face")
            // Recorded hovered knob at 180.60 s: 84.25 nits over its dark ring.
            .group_hover("volume-slider", |style| style.bg(rgba((palette.accent << 8) | 0xec)))
            .into_any_element()
    } else {
        dot.into_any_element()
    };
    div().id("slider-thumb").absolute().top(px(6.0)).left(px(center - 10.0))
        .size(px(20.0)).rounded_full().bg(rgb(if palette.light { 0xffffff } else { 0x454545 }))
        .flex().items_center().justify_center()
        .child(dot)
        .when(enabled, |thumb| thumb.on_hover(cx.listener(move |view, over: &bool, _, cx| {
            view.thumb_motion[index].hovered = *over;
            cx.notify();
        })))
}

fn dark_linear_transport(view: &MediaApp, palette: Palette) -> bool {
    !palette.light && !palette.high_contrast && gpui_windows::uses_linear_composition(view.hwnd)
}

fn slider_track(view: &MediaApp, enabled: bool) -> gpui::Rgba {
    let palette = view.palette();
    if dark_linear_transport(view, palette) {
        // Original 257 s rail over a black band and the brighter dialog.
        // Fit in linear light to preserve the picture beneath the rail.
        return if enabled { rgba(0xf7f7f759) } else { rgb(0x5b5e61) };
    }
    rgba(match (palette.light, enabled) {
        (true, true) => 0x00000072,
        (true, false) => 0x00000051,
        (false, true) => 0xffffff8b,
        (false, false) => 0xffffff3f,
    })
}

fn timeline(
    view: &MediaApp,
    layout: &TransportLayout,
    width: f32,
    window: &Window,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let position = view.scrub.as_ref().map_or(view.state.position, |scrub| scrub.target);
    let accent = view.palette().accent;
    let duration = view.scrub.as_ref().map_or(view.state.duration, |scrub| scrub.duration);
    let held = view.scrub.as_ref().is_some_and(|scrub| scrub.held);
    let seekable = (view.state.can_seek() || held) && (!view.now_playing || view.chrome.interactive());
    let inset = if view.now_playing { layout.timeline_inset as f32 } else { 16.0 };
    let clock_width = if view.now_playing { layout.clock_width as f32 } else { 59.0 };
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
        .when(view.now_playing && !window.is_fullscreen() && !view.mini_player(false), |rail| rail.top(px(-1.0)))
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
        .child(slider_thumb(view, 0, thumb, view.state.can_seek(), held, window, cx));
    if seekable {
        let handle = cx.weak_entity();
        let generation = view.state.generation;
        let gesture = gpui::canvas(
            |bounds, window, _| window.insert_hitbox(bounds, gpui::HitboxBehavior::Normal),
            move |bounds, hitbox, window, _| {
                let width = f32::from(bounds.size.width);
                let target = move |x: gpui::Pixels, offset: f32| {
                    f64::from(slider_fraction(width, f32::from(x - bounds.left()) - offset)) * duration
                };
                let down = handle.clone();
                window.on_mouse_event(move |event: &gpui::MouseDownEvent, phase, window, cx| {
                    if phase.bubble() && event.button == MouseButton::Left && hitbox.is_hovered(window) {
                        let _ = down.update(cx, |view, cx| {
                            view.dismiss_menu();
                            view.sync_menu_focus(window, cx);
                            let dx = f32::from(event.position.x - bounds.left()) - thumb_center(width, progress);
                            let dy = f32::from(event.position.y - bounds.center().y);
                            let offset = if dx * dx + dy * dy <= 100.0 { dx } else { 0.0 };
                            view.begin_scrub(generation, target(event.position.x, offset), offset, cx);
                        });
                    }
                });
                // Capture-phase window listeners follow the same physical drag
                // outside both the narrow rail and the client's boundaries.
                let motion = handle.clone();
                window.on_mouse_event(move |event: &gpui::MouseMoveEvent, phase, _, cx| {
                    if phase.capture() && event.pressed_button == Some(MouseButton::Left) {
                        let _ = motion.update(cx, |view, cx| {
                            if let Some(scrub) = &view.scrub && scrub.held && scrub.generation == generation {
                                view.move_scrub(target(event.position.x, scrub.grab_offset), cx);
                            }
                        });
                    }
                });
                window.on_mouse_event(move |event: &gpui::MouseUpEvent, phase, _, cx| {
                    if phase.capture() && event.button == MouseButton::Left {
                        let _ = handle.update(cx, |view, cx| {
                            if let Some(scrub) = &view.scrub && scrub.held && scrub.generation == generation {
                                view.finish_scrub(target(event.position.x, scrub.grab_offset), cx);
                            }
                        });
                    }
                });
            },
        ).absolute().inset_0();
        slider = slider.focusable().tab_stop(true).cursor_pointer().child(gesture);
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
                .when(duration > 0.0, |clock_box| clock_box.child(clock((duration - position).max(0.0)))),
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
    button(
        "play-pause",
        if playing { "Pause" } else { "Play" },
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
        button.border(px(border)).border_color(rgba((color << 8) | alpha))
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

fn transport(
    view: &MediaApp,
    layout: &TransportLayout,
    width: f32,
    window: &Window,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let has_media = view.current.is_some();
    let size = layout.play_size as f32;
    let can_play = has_media || !view.queue.is_empty();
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
    let full = window.is_fullscreen();
    let side = px(((width - layout.center_width as f32) / 2.0).max(0.0));
    let preview =
        !view.now_playing && layout.shows(TransportLayout::ARTWORK) && view.state.extent != 0;
    let preview_top = px((layout.footer_height - layout.bottom_inset - 77.0).max(0.0) as f32);
    let preview_right = px(layout.artwork_width as f32 + 5.0);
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
    let center = div()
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
            row.child(icon_button(
                "previous",
                "Previous",
                "\u{e622}",
                Command::Previous,
                view.can_previous(),
                cx,
            ))
        })
        .when(layout.shows(TransportLayout::SKIP), |row| {
            row.child(icon_button(
                "back-ten",
                "Skip back 10 seconds",
                "\u{ed3c}",
                Command::Native(Action::Back10, 0.0),
                view.state.can_seek(),
                cx,
            ))
        })
        .child(play_button(view, size, cx))
        .when(layout.shows(TransportLayout::SKIP), |row| {
            row.child(icon_button(
                "skip-thirty",
                "Skip forward 30 seconds",
                "\u{ed3d}",
                Command::Native(Action::Forward30, 0.0),
                view.state.can_seek(),
                cx,
            ))
        })
        .when(layout.shows(TransportLayout::ADJACENT), |row| {
            row.child(icon_button(
                "next",
                "Next",
                "\u{e623}",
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
        });
    let title = view.title.clone();
    let left = div()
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
            row.child(menu_bar::compact_button(view, cx))
                .child(div().h_full().flex_1().window_control_area(WindowControlArea::Drag))
        })
        .when(view.now_playing && !view.mini_player(full) && view.is_bluray(), |row| {
            row.child(ui_button("bluray-home", "Blu-ray top menu", Command::Navigate(
                NavigationKind::DiscMenu, DiscAction::Open as i32),
                view.navigation.as_ref().is_some_and(Navigation::has_menu), cx)
                .flex_none().w(px(36.0)).child(system_glyph("\u{e80f}", 16.0)))
        })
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
        );
    let volume = match (view.state.muted(), view.state.volume) {
        (true, _) => "\u{e74f}",
        (_, 0) => "\u{e992}",
        (_, 1..=33) => "\u{e993}",
        (_, 34..=66) => "\u{e994}",
        _ => "\u{e995}",
    };
    let right = div()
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
            let configured = view.state.supports(Capability::RtxConfigured);
            let requested = view.state.supports(Capability::RtxRequested);
            let toggle = vsr_toggle(view.state.generation, configured, requested);
            let rtx = command_available(view, toggle);
            let rtx_columns = 3 + (if windows { 2 } else { 0 }) + usize::from(volume_visible);
            row.when(rtx && columns >= rtx_columns, |row| {
                let label = if configured || requested { "Disable NVIDIA RTX Video Super Resolution" }
                    else { "Enable NVIDIA RTX Video Super Resolution" };
                let p = view.palette();
                row.child(ui_button("rtx-vsr", label, toggle, true, cx)
                    .w(px(40.0)).mx(px(2.0)).flex_none()
                    .when(configured && requested, |b| b.bg(rgba(p.surface)).text_color(rgb(p.accent)))
                    .text_size(px(11.0)).font_weight(FontWeight::SEMIBOLD).child("VSR"))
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
        });
    div()
        .id("transport")
        .track_focus(&view.transport_focus)
        .absolute()
        .left(px(0.0))
        .right(px(0.0))
        .bottom(px(
            -TRANSPORT_HIDE_OFFSET.min(layout.footer_height as f32) * (1.0 - view.chrome.opacity)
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
            let seam = if view.palette().light { 0xc9c9ce } else { 0x1b1c22 };
            panel.child(div().absolute().left(px(0.0)).right(px(0.0)).top(px(0.0)).h(px(1.0)).bg(rgb(seam)))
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

fn open_controls(view: &MediaApp, cx: &Context<MediaApp>) -> Stateful<Div> {
    let welcome =
        view.page == Page::Home && view.recent.is_empty() && view.library_query.is_empty();
    let palette = view.palette();
    track_menu_anchor(
        div()
            .id("open-split")
            .flex()
            .flex_none()
            .items_center()
            .rounded(px(4.0))
            .bg(rgba(0xffffff12))
            .when(welcome, |split| {
                split
                    .bg(rgb(palette.accent))
                    .text_color(rgb(palette.accent_ink))
            })
            .border_1()
            .border_color(rgba(0xffffff14))
            .text_size(px(14.0))
            .child(
                ui_button("open-files", "Open file(s)", Command::OpenFiles, true, cx)
                    .gap(px(7.0))
                    .px(px(10.0))
                    .child(glyph("\u{e838}", 14.0))
                    .child("Open file(s)"),
            )
            .child(menu_toggle(
                menu_control(
                    "open-menu",
                    "Open options",
                    Command::ToggleMenu(Menu::Open),
                    view,
                    cx,
                )
                .w(px(34.0))
                .border_l_1()
                .border_color(rgba(0xffffff12))
                .child(glyph("\u{e70d}", 10.0)),
                view,
                Menu::Open,
                cx,
            )),
        view,
        Menu::Open,
    )
}

fn home_welcome(view: &MediaApp, available: f32, cx: &Context<MediaApp>) -> Stateful<Div> {
    let artwork = if available >= 720.0 { 264.0 } else { 168.0 };
    let stack = available < 420.0;
    div().id("home-welcome").min_h_0().overflow_y_scroll().flex_1().child(
        div().min_h_full().flex().items_center().justify_center()
            .when(available >= 720.0, |row| row.pt(px(44.0)))
            .child(
            div().w_full().max_w(px(670.0)).flex().items_center()
                .when(stack, |panel| panel.flex_col())
                .gap(px(if available >= 720.0 { 32.0 } else { 12.0 }))
                .py(px(12.0))
                .child(if view.options.home_gradient {
                    img(view.options.assets.join("HomeGradient.png"))
                        .size(px(artwork)).flex_none().object_fit(gpui::ObjectFit::Contain).into_any_element()
                } else { player_mark(artwork).into_any_element() })
                .child(div().min_w_0().max_w(px(416.0)).flex().flex_col().items_start().gap(px(8.0))
                    .child(div().text_size(px(28.0)).line_height(px(36.0)).font_weight(FontWeight::SEMIBOLD)
                        .child("Meet the new Media Player"))
                    .child(div().text_color(rgb(view.palette().muted)).line_height(px(20.0))
                        .child("Use this app to play your audio and video files and explore your personal libraries."))
                    .child(open_controls(view, cx))),
        ),
    )
}

fn navigation_marker(
    rows: Rc<Cell<[Option<Bounds<gpui::Pixels>>; crate::navigation::ROWS]>>,
    pose: crate::navigation::Pose,
    selected: Page,
    palette: Palette,
) -> impl IntoElement {
    gpui::canvas(|_, _, _| {}, move |_, (), window, _| {
        let rows = rows.get();
        let Some(target) = rows[selected as usize] else { return };
        let centers = rows.map(|r| f32::from(r.unwrap_or(target).center().y));
        let (top, height) = pose.geometry(centers, selected);
        let bounds = Bounds::new(point(target.left(), px(top)), size(px(3.0), px(height)));
        let paint = |window: &mut Window, ink| {
            let mut mark = gpui::fill(bounds, rgb(ink));
            mark.corner_radii = px(1.5).into();
            window.paint_quad(mark);
        };
        paint(window, palette.accent);
        if palette.high_contrast {
            let pointer = window.mouse_position();
            for (i, row) in rows.iter().enumerate() {
                if let Some(row) = row && (i == selected as usize || row.contains(&pointer)) {
                    window.with_content_mask(Some(gpui::ContentMask { bounds: *row }), |window| {
                        paint(window, palette.accent_ink)
                    });
                }
            }
        }
    }).absolute().inset_0()
}

fn library(
    view: &MediaApp,
    layout: &TransportLayout,
    width: f32,
    height: f32,
    window: &Window,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let palette = view.palette();
    let short = height - TITLE_HEIGHT - (layout.footer_height as f32) < 352.0;
    let wide = width >= 1100.0;
    let expanded = wide || view.sidebar_open;
    let sidebar = if wide {
        320.0
    } else if width >= 500.0 {
        48.0
    } else {
        0.0
    };
    let drawer = !wide && view.sidebar_open;
    let content_width = width - sidebar;
    let margin = if content_width >= 640.0 {
        56.0
    } else if content_width >= 480.0 {
        24.0
    } else {
        16.0
    };
    let available = content_width - margin * 2.0;
    let stack_heading = available - (if sidebar == 0.0 { 48.0 } else { 0.0 }) < 300.0;
    let welcome =
        view.page == Page::Home && view.recent.is_empty() && view.library_query.is_empty();
    let pages = [
        (Page::Home, "\u{e80f}"),
        (Page::Music, "\u{e940}"),
        (Page::Videos, "\u{e8b2}"),
        (Page::Queue, "\u{e93f}"),
        (Page::Playlists, "\u{ed3b}"),
    ];
    let (pose, moving) = crate::navigation::Motion::sample(
        view.navigation_motion.as_ref(), view.page, Instant::now(), cx.reduce_motion(),
    );
    if moving && (sidebar > 0.0 || drawer) {
        window.request_animation_frame();
    }
    let row_bounds = Rc::new(Cell::new([None; crate::navigation::ROWS]));
    let item = |page: Page, icon| {
        let selected = page == view.page;
        let rows = Rc::clone(&row_bounds);
        button(page.title(), page.title(), Command::Page(page), true, cx)
            .relative()
            .h(px(36.0))
            .flex_none()
            .w_full()
            .justify_start()
            .pl(px(12.0))
            .gap(px(16.0))
            .when(selected, |button| button.bg(palette.navigation_fill())
                .when(palette.high_contrast, |button| button.text_color(rgb(palette.accent_ink))))
            .hover(move |style| if palette.high_contrast {
                style.bg(rgb(palette.accent)).text_color(rgb(palette.accent_ink))
            } else { style.bg(rgba(0xffffff0f)) })
            .active(move |style| if palette.high_contrast {
                style.bg(rgb(palette.accent)).text_color(rgb(palette.accent_ink))
            } else { style.bg(rgba(0xffffff0a)) })
            .when(palette.high_contrast, |button| button.focus_visible(move |style| {
                style.border_1().border_color(rgb(if selected { palette.accent_ink } else { palette.text }))
            }))
            .child(glyph(icon, 16.0))
            .when(expanded, |button| button.child(page.title()))
            .child(gpui::canvas(move |bounds, _, _| {
                let mut current = rows.get();
                current[page as usize] = Some(bounds);
                rows.set(current);
            }, |_, (), _, _| {}).absolute().inset_0())
    };
    let mut entries: Vec<_> = view.recent.iter().collect();
    if !view.library_query.is_empty() {
        entries.retain(|path| {
            media_title(path)
                .to_lowercase()
                .contains(&view.library_query)
        });
    }
    entries.truncate(30);
    let sidebar_toggle = || {
        let button = ui_button(
            "sidebar-toggle",
            "Navigation",
            Command::ToggleSidebar,
            true,
            cx,
        )
        .w(px(40.0))
        .flex_none()
        .aria_expanded(view.sidebar_open)
        .child(system_glyph("\u{e700}", 16.0));
        [true, false].into_iter().fold(button, |button, open| {
            let action = if open {
                AccessibleAction::Expand
            } else {
                AccessibleAction::Collapse
            };
            let entity = cx.weak_entity();
            button.on_a11y_action(action, move |_, window, cx| {
                let _ = entity.update(cx, |view, cx| {
                    if view.sidebar_open != open {
                        view.command(Command::ToggleSidebar, window, cx);
                    }
                });
            })
        })
    };
    let search_button = || {
        if expanded {
            crate::search::field(view, window, cx)
        } else {
            ui_button("library-search", "Search", Command::Search, true, cx)
                .child(glyph("\u{e721}", 12.0))
        }
    };
    let navigation_panel = || {
        div()
            .id("navigation")
            .overflow_y_scroll()
            .relative()
            .w(px(if expanded {
                320.0_f32.min(width - 8.0)
            } else {
                sidebar
            }))
            .h_full()
            .flex_none()
            .px(px(4.0))
            .pt(px(TITLE_HEIGHT + if wide { 16.0 } else { 0.0 }))
            .pb(px(6.0))
            .gap(px(4.0))
            .flex()
            .flex_col()
            .bg(rgb(palette.pane_end))
            .child(
                div()
                    .absolute()
                    .inset_0()
                    .flex()
                    .flex_col()
                    .child(
                        div()
                            .w_full()
                            .h(gpui::relative(0.56))
                            .bg(palette.navigation_material(false)),
                    )
                    .child(
                        div()
                            .w_full()
                            .flex_1()
                            .bg(palette.navigation_material(true)),
                    ),
            )
            .when(!wide, |panel| panel.child(sidebar_toggle()))
            .child(search_button().flex_none().mb(px(10.0)))
            .text_size(px(14.0))
            .children(pages[..3].iter().map(|&(page, icon)| item(page, icon)))
            .child(div().w_full().h(px(1.0)).bg(rgba(palette.border)))
            .children(pages[3..].iter().map(|&(page, icon)| item(page, icon)))
            .child(div().flex_1())
            .child(item(Page::Settings, "\u{e713}").mb(px(1.0)))
            .child(navigation_marker(Rc::clone(&row_bounds), pose, view.page, palette))
    };
    let section = div()
        .id("library")
        .absolute()
        .left(px(0.0))
        .right(px(0.0))
        .top(px(0.0))
        .bottom(px(layout.footer_height as f32))
        .flex()
        .bg(rgb(palette.content_end));
    section
        .when(sidebar > 0.0 && !drawer, |library| {
            library.child(navigation_panel())
        })
        .when(drawer && sidebar > 0.0, |library| {
            library.child(div().w(px(sidebar)).flex_none())
        })
        .child(
            div()
                .id(("library-content", view.page as usize))
                .relative()
                .min_w(px(0.0))
                .flex_1()
                .h_full()
                .px(px(margin))
                .pt(px(TITLE_HEIGHT + if short { 4.0 } else { 8.0 }))
                .pb(px(if short { 4.0 } else { 24.0 }))
                .when(short, |page| page.overflow_y_scroll())
                .bg(palette.page_material())
                .flex()
                .flex_col()
                .child(
                    div()
                        .w_full()
                        .flex()
                        .flex_none()
                        .items_center()
                        .justify_between()
                        .gap(px(12.0))
                        .when(stack_heading, |header| {
                            header.flex_col().items_start().gap(px(4.0))
                        })
                        .child(
                            div()
                                .flex()
                                .min_w(px(0.0))
                                .items_center()
                                .gap(px(10.0))
                                .when(sidebar == 0.0, |heading| heading.child(sidebar_toggle()))
                                .child(
                                    div()
                                        .truncate()
                                        .font_family("Segoe UI Variable Display")
                                        .text_size(px(if short { 20.0 } else { 40.0 }))
                                        .line_height(px(if short { 28.0 } else { 52.0 }))
                                        .font_weight(FontWeight::SEMIBOLD)
                                        .child(view.page.heading()),
                                ),
                        )
                        .when(view.page == Page::Videos && available >= 560.0, |header| {
                            header
                                .child(library_ui::video_tabs(view, cx))
                                .child(div().flex_1())
                        })
                        .when(
                            (view.page == Page::Home && (!welcome || short))
                                || view.page == Page::Queue,
                            |header| header.child(open_controls(view, cx)),
                        )
                        .when(
                            matches!(view.page, Page::Music | Page::Videos)
                                && !view.browser.items(view.page).is_empty(),
                            |header| {
                                header.child(library_ui::command_button(
                                    "add-library-folder",
                                    "Add folder",
                                    "\u{e8f4}",
                                    Command::LibraryFolder(view.page == Page::Music),
                                    false,
                                    palette,
                                    cx,
                                ))
                            },
                        ),
                )
                .when(view.page == Page::Videos && available < 560.0, |content| {
                    content.child(library_ui::video_tabs(view, cx))
                })
                .when(view.page != Page::Home, |content| {
                    // Keep a usable viewport for virtual lists under their
                    // toolbars. The outer page scrolls in a short window.
                    let body = library_ui::body(view, available, cx)
                        .when(short, |body| body.min_h(px(260.0)));
                    content.child(body)
                })
                .when(view.page == Page::Home && !welcome, |content| {
                    content.child(
                        div()
                            .mt(px(if short { 4.0 } else { 28.0 }))
                            .mb(px(if short { 4.0 } else { 26.0 }))
                            .text_size(px(if short { 14.0 } else { 20.0 }))
                            .font_weight(FontWeight::SEMIBOLD)
                            .child("Recent media"),
                    )
                })
                .when(welcome && short, |content| {
                    content.child(
                        div()
                            .mt(px(12.0))
                            .text_color(rgb(palette.muted))
                            .child("Open a file or drop music and videos here."),
                    )
                })
                .when(welcome && !short, |content| {
                    content.child(home_welcome(view, available, cx))
                })
                .when(!welcome && view.page == Page::Home, |content| {
                    content.child(
                        div()
                            .id("media-list")
                            .flex()
                            .flex_wrap()
                            .gap(px(16.0))
                            .overflow_y_scroll()
                            .flex_1()
                            .children(entries.iter().enumerate().map(|(index, path)| {
                                let path = (*path).clone();
                                let thumbnail =
                                    view.thumbnails.get(&path).and_then(|image| image.clone());
                                let fallback = thumbnail.is_none();
                                div()
                                    .id(("library-item", index))
                                    .w(px(168.0))
                                    .h(px(208.0))
                                    .flex_none()
                                    .px(px(4.0))
                                    .py(px(4.0))
                                    .rounded(px(4.0))
                                    .hover(|style| style.bg(rgba(0xffffff0f)))
                                    .cursor_pointer()
                                    .role(Role::Button)
                                    .aria_label(media_title(&path))
                                    .focusable()
                                    .tab_stop(true)
                                    .child(
                                        div()
                                            .h(px(160.0))
                                            .w_full()
                                            .rounded(px(4.0))
                                            .overflow_hidden()
                                            .bg(rgb(0x171717))
                                            .flex()
                                            .items_center()
                                            .justify_center()
                                            .when(fallback, |tile| {
                                                tile.child(glyph(
                                                    if media_extension(&path) == Some(true) {
                                                        "\u{e8b2}"
                                                    } else {
                                                        "\u{e940}"
                                                    },
                                                    28.0,
                                                ))
                                            })
                                            .when_some(thumbnail, |tile, image| {
                                                tile.child(
                                                    img(image)
                                                        .size_full()
                                                        .object_fit(gpui::ObjectFit::Cover),
                                                )
                                            }),
                                    )
                                    .child(
                                        div()
                                            .mt(px(5.0))
                                            .text_size(px(14.0))
                                            .truncate()
                                            .font_weight(FontWeight::SEMIBOLD)
                                            .child(media_title(&path)),
                                    )
                                    .on_click(cx.listener(move |view, _, _, cx| {
                                        view.open_path(path.clone(), cx)
                                    }))
                            })),
                    )
                })
                .when(!welcome && view.page == Page::Home, |content| {
                    content.child(
                        div()
                            .text_color(rgb(palette.muted))
                            .text_size(px(12.0))
                            .child(format!(
                                "{} {}",
                                entries.len(),
                                if entries.len() == 1 { "item" } else { "items" }
                            )),
                    )
                }),
        )
        .when(drawer, |main| {
            main.child(
                div()
                    .id("navigation-dismiss")
                    .absolute()
                    .inset_0()
                    .bg(rgba(0x00000033))
                    .on_click(cx.listener(|view, _, _, cx| {
                        view.sidebar_open = false;
                        cx.notify();
                    })),
            )
            .child(
                navigation_panel()
                    .absolute()
                    .top(px(0.0))
                    .left(px(0.0))
                    .bottom(px(0.0))
                    .block_mouse_except_scroll(),
            )
        })
}

// A stopped item can be replayed. Only a playing or paused, non-retired
// graph can accept commands targeting its streams or renderer.
#[derive(Clone, Copy)]
struct PlaybackMenu {
    generation: u64,
    engine: Engine,
    media: bool,
    queued: bool,
    ready: bool,
    opening: bool,
    seek: bool,
    video: bool,
    disc: bool,
}

impl PlaybackMenu {
    fn from_view(view: &MediaApp) -> Self {
        let state = &view.state;
        Self {
            generation: state.generation,
            engine: view.engine,
            media: view.current.is_some(),
            queued: !view.queue.is_empty(),
            ready: state.ready() && !state.retired(),
            opening: state.opening() && !state.retired(),
            seek: state.can_seek(),
            video: state.extent != 0
                || view.current.as_deref().and_then(media_extension) == Some(true),
            disc: view.disc,
        }
    }

    fn blocked(self, action: Command, supports: impl Fn(Capability) -> bool) -> Option<&'static str> {
        use Command as C;
        if let C::Rtx(owner, _) | C::SelectTrack(owner, ..) = action
            && owner != self.generation
        {
            return Some(SESSION_CHANGED);
        }
        // These actions can be meaningful before a graph exists or after it
        // retires. In particular Stop may cancel an opening and Play can replay.
        match action {
            C::PlayPause if self.opening => return Some("Wait for the current file to finish opening."),
            C::PlayPause => return (!self.media && !self.queued).then_some("Open media or add a queue item."),
            C::Native(Action::Stop, _) => return (!(self.media && (self.ready || self.opening)))
                .then_some("Nothing is playing or opening."),
            C::Properties | C::ShowPlaying => return (!self.media).then_some("Open media first."),
            C::CaptionStyle(_) | C::Submenu(Menu::SubtitleStyles) => return (self.engine != Engine::MpcNative)
                .then_some("Text subtitle styles require the native MPC engine."),
            C::CastUnavailable => return Some("Casting is unavailable in this build."),
            _ => {}
        }

        let feature = match action {
            C::Equalizer => Some(Capability::Equalizer),
            C::SaveSnapshot => Some(Capability::Snapshot),
            C::SubtitleFile => Some(Capability::ExternalSubtitles),
            C::Native(Action::NextFrame, _) => Some(Capability::FrameStep),
            C::Native(Action::PreviousChapter | Action::NextChapter, _)
            | C::Submenu(Menu::Chapters) | C::Navigate(NavigationKind::Chapter, _) => Some(Capability::Chapters),
            C::Native(Action::RendererSettings, _) => {
                if !self.video { return Some("Open a video to adjust its renderer."); }
                Some(Capability::RendererSettings)
            }
            C::Rtx(..) => {
                if !matches!(self.engine, Engine::Vlc | Engine::MpcNative) {
                    return Some("RTX Video Super Resolution requires VLC or the native MPC engine.");
                }
                Some(Capability::RtxAvailable)
            }
            C::Submenu(Menu::SubtitleTiming) | C::EnterDelay(DelayTarget::Subtitle)
            | C::TimingDelay(DelayTarget::Subtitle, _) => Some(Capability::TimingDelays),
            C::Submenu(Menu::AudioTiming) | C::EnterDelay(DelayTarget::Audio)
            | C::TimingDelay(DelayTarget::Audio, _) => {
                if self.engine == Engine::MpcNative { return Some("This engine cannot adjust audio timing."); }
                Some(Capability::TimingDelays)
            }
            C::GoTo | C::AddBookmark | C::SeekBookmark(_) | C::Submenu(Menu::Bookmarks)
            | C::Native(Action::Back10 | Action::Forward30 | Action::Seek, _)
            | C::Loop(LoopAction::SetStart | LoopAction::SetEnd) => {
                if !self.seek { return Some("This source cannot seek."); }
                None
            }
            C::Submenu(Menu::Disc | Menu::DiscTitles)
            | C::Navigate(NavigationKind::Title | NavigationKind::DiscMenu, _) => {
                if !self.disc { return Some("Open a disc first."); }
                None
            }
            C::VolumeDelta(_) | C::Native(Action::Rate, _) | C::Navigate(NavigationKind::VideoTrack, _)
            | C::SelectTrack(..)
            | C::Submenu(Menu::Speed | Menu::AudioTracks | Menu::SubtitleTracks | Menu::VideoTracks) => None,
            _ => return None,
        };
        if !self.media || !self.ready {
            return Some("Wait for media to be playing or paused.");
        }
        feature.filter(|&cap| !supports(cap)).map(|_| "The current playback engine or source lacks this feature.")
    }
}

const SESSION_CHANGED: &str = "The media changed. Reopen this menu.";

// A pending request can already be withdrawn. Only the renderer's confirmation
// sets the menu check mark, even if the driver has not acted on a request yet.
fn vsr_toggle(generation: u64, configured: bool, requested: bool) -> Command {
    Command::Rtx(generation, !(configured || requested))
}

pub(super) fn command_available(view: &MediaApp, action: Command) -> bool {
    use crate::open_media::{Action::Show, Tab};
    match action {
        Command::OpenNetwork => view.options.engines.contains(&Engine::Vlc),
        Command::OpenDvd | Command::Media(Show(Tab::Disc)) => view.route_for(crate::SourceKind::Dvd).is_some(),
        Command::Media(Show(Tab::Capture)) => view.route_for(crate::SourceKind::Capture).is_some(),
        _ => PlaybackMenu::from_view(view).blocked(action, |cap| view.state.supports(cap)).is_none(),
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum MenuRole {
    Action,
    Submenu,
    Choice,
    Toggle,
}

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
    pub(super) fn new(menu: Menu, label: impl Into<SharedString>, shortcut: &'static str,
                      action: Command, enabled: bool) -> Self {
        use Command as C;
        let role = match action {
            C::Submenu(_) => MenuRole::Submenu,
            C::SelectTrack(..) | C::CaptionStyle(_) | C::LibrarySort(_) | C::ShowFolder(_)
            | C::Engine(_) | C::Native(Action::Rate, _)
            | C::Navigate(NavigationKind::Title | NavigationKind::Chapter | NavigationKind::VideoTrack, _) => MenuRole::Choice,
            C::Rtx(..) | C::Pin => MenuRole::Toggle,
            _ => MenuRole::Action,
        };
        Self {
            label: label.into(), shortcut, action, role, checked: false,
            separator: menu_separator(menu, action),
            owner: match action {
                C::Rtx(generation, _) | C::SelectTrack(generation, ..) => Some(generation),
                _ => None,
            },
            disabled: (!enabled).then_some(match action {
                C::OpenNetwork => "Open network streams in the full player with VLC.",
                C::SelectTrack(..) | C::Submenu(Menu::AudioTracks | Menu::SubtitleTracks) => "No matching tracks are available.",
                _ => "Unavailable for the current source or player.",
            }),
        }
    }

    pub(super) fn checked(mut self, value: bool) -> Self {
        self.checked = value;
        self
    }

    fn bind(&mut self, session: u64, state: PlaybackMenu, supports: impl Fn(Capability) -> bool) {
        use Command as C;
        if matches!(self.action,
            C::PlayPause | C::Native(Action::Stop | Action::Seek | Action::Back10 | Action::Forward30 |
                Action::NextFrame | Action::Rate | Action::PreviousChapter | Action::NextChapter |
                Action::RendererSettings, _) | C::Rtx(..) | C::SelectTrack(..) | C::Navigate(..)
            | C::TimingDelay(..) | C::EnterDelay(_) | C::GoTo | C::Equalizer | C::SaveSnapshot | C::SubtitleFile
            | C::Loop(_) | C::AddBookmark | C::SeekBookmark(_) | C::ClearBookmarks | C::Properties
            | C::Submenu(Menu::Speed | Menu::Bookmarks | Menu::AbRepeat | Menu::AudioTiming |
                Menu::SubtitleTiming | Menu::AudioTracks | Menu::SubtitleTracks | Menu::VideoTracks |
                Menu::DiscTitles | Menu::Disc | Menu::Chapters | Menu::Advanced)
        ) {
            self.owner.get_or_insert(session);
            if session != state.generation {
                self.disabled = Some(SESSION_CHANGED);
                return;
            }
        }
        self.disabled = state.blocked(self.action, supports).or(self.disabled);
    }

    pub fn enabled(&self) -> bool { self.disabled.is_none() }

    pub fn invocation(&self, generation: u64) -> Option<Command> {
        if self.owner.is_some_and(|owner| owner != generation) { return None; }
        self.enabled().then_some(self.action)
    }
}

pub(crate) fn menu_rows(view: &MediaApp, menu: Menu, full: bool) -> Vec<MenuEntry> {
    let mut rows = build_menu(view, menu, full);
    let state = PlaybackMenu::from_view(view);
    for row in &mut rows {
        row.bind(view.menu_session, state, |cap| view.state.supports(cap));
    }
    rows
}

fn build_menu(
    view: &MediaApp,
    menu: Menu,
    full: bool,
) -> Vec<MenuEntry> {
    use Command as C;
    let has_media = view.current.is_some();
    let can_play = has_media || !view.queue.is_empty();
    let supports = |feature| view.state.supports(feature);
    let resume_label = if view.state.playing() {
        "Pause"
    } else {
        "Play"
    };
    let mute = C::Native(Action::Mute, f64::from(!view.state.muted()));
    let mute_label = if view.state.muted() { "Unmute" } else { "Mute" };
    let full_label = if full {
        "Exit fullscreen"
    } else {
        "Fullscreen"
    };
    let row = |label: &'static str, keys, action, enabled| MenuEntry::new(menu, label, keys, action, enabled);
    let style_menu = || row("Subtitle styles (MPC text)", "", C::Submenu(Menu::SubtitleStyles), true);
    let tracks = |kind| {
        view.navigation
            .as_ref()
            .map_or_else(Vec::new, |navigation| {
                navigation
                    .tracks(kind)
                    .iter()
                    .map(|track| {
                        MenuEntry::new(menu, track.label.clone(), "", C::Navigate(kind, track.id), true)
                            .checked(track.selected)
                    })
                    .collect()
            })
    };
    let dvd = |action: DiscAction| C::Navigate(NavigationKind::DiscMenu, action as i32);
    let has_disc_menu = view.navigation.as_ref().is_some_and(Navigation::has_menu);
    let interactive_disc = view.disc_keys_enabled();
    match menu {
        Menu::Media | Menu::Open => {
            let split = menu == Menu::Open;
            let mut rows = vec![
                row(
                    "Open file(s)…",
                    if split { "F" } else { "Ctrl+O" },
                    C::OpenFiles,
                    true,
                ),
                row(
                    "Open folder…",
                    if split { "O" } else { "" },
                    C::OpenFolder,
                    true,
                ),
                row(
                    "Open network stream…",
                    if split { "U" } else { "Ctrl+U" },
                    C::OpenNetwork,
                    view.options.engines.contains(&Engine::Vlc),
                ),
                row(
                    "Open DVD folder…",
                    "",
                    C::OpenDvd,
                    view.route_for(crate::SourceKind::Dvd).is_some(),
                ),
                row("Open multiple files…", if split { "" } else { "Ctrl+Shift+O" },
                    C::Media(crate::open_media::Action::Show(crate::open_media::Tab::Files)), true),
                row("Open disc…", if split { "" } else { "Ctrl+D" },
                    C::Media(crate::open_media::Action::Show(crate::open_media::Tab::Disc)),
                    view.route_for(crate::SourceKind::Dvd).is_some()),
                row("Open capture device…", if split { "" } else { "Ctrl+Shift+C" },
                    C::Media(crate::open_media::Action::Show(crate::open_media::Tab::Capture)),
                    view.route_for(crate::SourceKind::Capture).is_some()),
            ];
            if menu == Menu::Media {
                rows.extend([
                    row(
                        "Open recent media",
                        "",
                        C::Submenu(Menu::Recent),
                        !view.recent.is_empty(),
                    ),
                    row(
                        "Save queue as playlist…",
                        "",
                        C::SavePlaylist,
                        !view.queue.is_empty(),
                    ),
                    row("Media properties", "", C::Properties, true),
                    row("Exit", "", C::Close, true),
                ]);
            }
            rows
        }
        Menu::Recent => view
            .recent
            .iter()
            .take(20)
            .enumerate()
            .map(|(index, path)| MenuEntry::new(menu, media_title(path), "", C::OpenRecent(index), true))
            .collect(),
        Menu::Playback => vec![
            row(resume_label, "Space", C::PlayPause, true),
            row("Stop", "", C::Native(Action::Stop, 0.0), true),
            row("Previous", "", C::Previous, view.can_previous()),
            row("Next", "", C::Next, view.can_next()),
            row("Back 10 seconds", "←", C::Native(Action::Back10, 0.0), true),
            row("Forward 30 seconds", "→", C::Native(Action::Forward30, 0.0), true),
            row("Go to time…", "Ctrl+G", C::GoTo, true),
            row("Next frame", "E", C::Native(Action::NextFrame, 0.0), true),
            row("Speed", "", C::Submenu(Menu::Speed), true),
            row("Bookmarks", "", C::Submenu(Menu::Bookmarks), true),
            row(
                "A–B repeat",
                "",
                C::Submenu(Menu::AbRepeat),
                view.state.can_seek() || view.loop_markers.has_start(),
            ),
            row("Title", "", C::Submenu(Menu::DiscTitles), true),
            row("Chapter", "", C::Submenu(Menu::Chapters), true),
            row("Disc menu", "", C::Submenu(Menu::Disc), true),
            row("Previous chapter", "", C::Native(Action::PreviousChapter, 0.0), true),
            row("Next chapter", "", C::Native(Action::NextChapter, 0.0), true),
            row(
                if view.queue.shuffled() {
                    "Shuffle off"
                } else {
                    "Shuffle on"
                },
                "",
                C::Shuffle,
                can_play,
            ),
            row("Cycle repeat mode", "", C::Repeat, can_play),
            row(
                "Advanced controls",
                "",
                C::Submenu(Menu::Advanced),
                has_media,
            ),
        ],
        Menu::Bookmarks => {
            let bookmarks = view
                .current
                .as_ref()
                .and_then(|path| view.bookmarks.get(path));
            let mut rows = vec![row("Add bookmark", "", C::AddBookmark, true)];
            if let Some(bookmarks) = bookmarks {
                rows.extend(bookmarks.iter().map(|seconds| {
                    MenuEntry::new(
                        menu, clock(*seconds),
                        "",
                        C::SeekBookmark(*seconds),
                        true,
                    )
                }));
                rows.push(row(
                    "Clear bookmarks",
                    "",
                    C::ClearBookmarks,
                    !bookmarks.is_empty(),
                ));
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
                    markers.has_start()
                        && view.state.position > markers.start,
                ),
                row(
                    "Clear A–B repeat",
                    "",
                    C::Loop(LoopAction::Clear),
                    markers.has_start(),
                ),
            ]
        }
        Menu::Audio => vec![
            row("Audio track", "", C::Submenu(Menu::AudioTracks), view.menu_tracks.iter().any(|(audio, _)| *audio)),
            row("Equalizer", "", C::Equalizer, true),
            row("Synchronization…", "", C::Submenu(Menu::AudioTiming), true),
            row("Increase volume", "↑", C::VolumeDelta(5), true),
            row("Decrease volume", "↓", C::VolumeDelta(-5), true),
            row(mute_label, "M", mute, true),
        ],
        Menu::Video => {
            let mut rows = vec![
                row("Video track", "", C::Submenu(Menu::VideoTracks), true),
                row(full_label, "F11", C::Fullscreen, true),
                row("Save video snapshot…", "", C::SaveSnapshot, true),
                row("Renderer settings…", "", C::Native(Action::RendererSettings, 0.0), true),
            ];
            let configured = supports(Capability::RtxConfigured);
            let toggle = vsr_toggle(view.menu_session, configured, supports(Capability::RtxRequested));
            if command_available(view, toggle) {
                rows.push(row("NVIDIA RTX Video Super Resolution", "", toggle, true).checked(configured));
            }
            rows
        }
        Menu::Subtitle => vec![
            row("Add subtitle file…", "", C::SubtitleFile, true),
            row(
                "Subtitle track",
                "",
                C::Submenu(Menu::SubtitleTracks),
                view.menu_tracks.iter().any(|(audio, _)| !audio),
            ),
            row("Synchronization…", "", C::Submenu(Menu::SubtitleTiming), true),
            style_menu(),
        ],
        Menu::SubtitleStyles => CaptionStyle::ALL
            .into_iter()
            .map(|style| {
                row(style.label(), "", C::CaptionStyle(style), true)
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
                    requested
                        .map_or_else(
                            || "No delay requested".to_string(),
                            |ms| format!("Last requested  {ms} ms"),
                        ),
                    "",
                    adjust(0),
                    false,
                ),
                row(
                    "50 ms earlier",
                    "",
                    adjust(delay.saturating_sub(50)),
                    delay.checked_sub(50).is_some(),
                ),
                row(
                    "50 ms later",
                    "",
                    adjust(delay.saturating_add(50)),
                    delay.checked_add(50).is_some(),
                ),
                row("Reset timing", "", adjust(0), true),
                row("Enter delay…", "", C::EnterDelay(target), true),
            ]
        }
        Menu::Tools => vec![
            row("Equalizer", "", C::Equalizer, true),
            row("Audio synchronization", "", C::Submenu(Menu::AudioTiming), true),
            row("Subtitle synchronization", "", C::Submenu(Menu::SubtitleTiming), true),
            row("Media properties", "", C::Properties, true),
            row("Settings", "", C::Page(Page::Settings), true),
        ],
        Menu::View => vec![
            row("Play queue", "", C::Page(Page::Queue), true),
            row("Now playing", "", C::ShowPlaying, true),
            row(
                if view.mini_player(full) {
                    "Exit mini player"
                } else {
                    "Mini player"
                },
                "",
                C::Mini,
                has_media && !full,
            ),
            row("Always on top", "", C::Pin, !full).checked(view.pinned),
            row("Playback engine", "", C::Submenu(Menu::Engine), true),
            row("Tools", "", C::Submenu(Menu::Tools), true),
            row("Bug reports", "", C::BugReports, true),
            row(
                if view.show_menu_bar { "Hide menu bar" } else { "Show menu bar" },
                "",
                C::ToggleMenuBar,
                !full,
            ),
            row("Settings", "", C::Page(Page::Settings), true),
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
            let mut rows = vec![row("Automatic", "", C::Engine(None), view.automatic_for_current().is_some())
                .checked(view.pinned_engine.is_none())];
            rows.extend(view.options.engines.iter().copied().map(|engine| {
                row(engine.label(), "", C::Engine(Some(engine)), source.accepts(engine))
                    .checked(view.pinned_engine == Some(engine))
            }));
            rows
        }
        Menu::LibrarySort => Sort::ALL
            .into_iter()
            .map(|sort| {
                row(sort.label(), "", C::LibrarySort(sort), true).checked(sort == view.browser.sort)
            })
            .collect(),
        Menu::LibraryFolders => std::iter::once(
            row("All folders", "", C::ShowFolder(None), true).checked(view.browser.folder.is_none())
        )
        .chain(
            view.browser.data.locations[1]
                .iter()
                .enumerate()
                .map(|(index, path)| {
                    MenuEntry::new(
                        menu, path.to_string_lossy().into_owned(), "",
                        C::ShowFolder(Some(view.browser.location_row(false, index))),
                        true,
                    ).checked(view.browser.folder.as_ref() == Some(path))
                }),
        )
        .collect(),
        Menu::LibraryAddTo => [
            row("Play queue", "", C::QueueSelection(false), true),
            row("New playlist…", "", C::CreatePlaylist(false), true),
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
                        menu, media_title(path),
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
                row("Play", "", C::Playlist(target, Play), playable),
                row(
                    "Add to play queue",
                    "",
                    C::Playlist(target, Enqueue),
                    playable,
                ),
                row(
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
                row("Play", "", C::PlayLibraryCard(card), playable),
                row("Play next", "", C::QueueLibraryCard(card, true), playable),
                row(
                    "Add to play queue",
                    "",
                    C::QueueLibraryCard(card, false),
                    playable,
                ),
            ]
        }
        Menu::Languages | Menu::AudioTracks | Menu::SubtitleTracks | Menu::Overflow
        | Menu::TransportAdvanced | Menu::OriginalTools => crate::transport_flyout::rows(view, menu, full),
        Menu::TitleOverflow => menu_bar::HEADINGS
            .iter()
            .map(|h| row(h.label, "", C::Submenu(h.menu), true))
            .chain([row(
                if view.show_menu_bar { "Hide menu bar" } else { "Show menu bar" },
                "",
                C::ToggleMenuBar,
                !full,
            )])
            .collect(),
        Menu::Advanced => vec![
            row("Video track", "", C::Submenu(Menu::VideoTracks), true),
            row("Title", "", C::Submenu(Menu::DiscTitles), true),
            row("Chapter", "", C::Submenu(Menu::Chapters), true),
            row("Disc menu", "", C::Submenu(Menu::Disc), true),
            row(
                "Open DVD folder…",
                "",
                C::OpenDvd,
                view.route_for(crate::SourceKind::Dvd).is_some(),
            ),
        ],
        Menu::VideoTracks => tracks(NavigationKind::VideoTrack),
        Menu::DiscTitles => tracks(NavigationKind::Title),
        Menu::Chapters => tracks(NavigationKind::Chapter),
        Menu::Disc => {
            let mut rows = vec![
            row("Open menu", "Home", dvd(DiscAction::Open), has_disc_menu),
            row("Move up", "↑", dvd(DiscAction::Up), interactive_disc),
            row("Move down", "↓", dvd(DiscAction::Down), interactive_disc),
            row("Move left", "←", dvd(DiscAction::Left), interactive_disc),
            row("Move right", "→", dvd(DiscAction::Right), interactive_disc),
            row(
                "Activate selection",
                "Enter",
                dvd(DiscAction::Activate),
                interactive_disc,
            ),
            ];
            if view.is_bluray() {
                rows.push(row("Pop-up menu", "P", dvd(DiscAction::Popup), has_disc_menu));
            }
            rows
        }
    }
}

const MENU_INSET: f32 = 8.0;
const MENU_ROW: f32 = 32.0;
const OPEN_MENU_ROW: f32 = 49.0;
const MENU_SEPARATOR: f32 = 7.0;

pub(super) fn menu_anchor_bounds(
    view: &MediaApp,
    menu: Menu,
    window: &Window,
) -> Option<gpui::Bounds<gpui::Pixels>> {
    view.menu_anchors
        .borrow()
        .get(&menu)
        .filter(|(viewport, _)| *viewport == window.viewport_size())
        .map(|(_, bounds)| *bounds)
}

pub(super) fn menu_separator(menu: Menu, command: Command) -> bool {
    matches!(
        (menu, command),
        (Menu::Languages, Command::SubtitleFile)
            | (Menu::Overflow, Command::Equalizer | Command::Submenu(Menu::TransportAdvanced))
            | (Menu::Media, Command::SavePlaylist | Command::Close)
            | (
                Menu::Playback,
                Command::Native(Action::Back10, _) | Command::Shuffle
            )
            | (Menu::Audio, Command::VolumeDelta(5))
            | (Menu::Tools, Command::Properties | Command::Page(Page::Settings))
    )
}

fn fade_in(panel: Stateful<Div>, id: impl Into<ElementId>, cx: &Context<MediaApp>) -> AnyElement {
    if cx.reduce_motion() { return panel.into_any_element(); }
    panel
        .with_animation(
            id,
            Animation::new(Duration::from_millis(140))
                .with_easing(|time| 1.0 - (1.0 - time).powi(3)),
            |panel, progress| panel.opacity(0.35 + progress * 0.65),
        )
        .into_any_element()
}

fn open_menu_help(command: Command) -> &'static str {
    match command {
        Command::OpenFiles => "Browse for local media",
        Command::OpenFolder => "Play media in a folder",
        Command::OpenNetwork => "Play a stream from an address",
        Command::OpenDvd => "Browse for a DVD video folder",
        Command::Media(crate::open_media::Action::Show(crate::open_media::Tab::Disc)) => "Blu-ray, DVD, audio CD or video CD",
        Command::Media(crate::open_media::Action::Show(crate::open_media::Tab::Files)) => "Arrange files and add subtitles",
        Command::Media(crate::open_media::Action::Show(crate::open_media::Tab::Capture)) => "Preview a camera or your desktop",
        _ => "",
    }
}

fn menu_icon(command: Command, playing: bool) -> Option<&'static str> {
    Some(match command {
        Command::CastUnavailable => "\u{ec15}",
        Command::Native(Action::RendererSettings, _) => "\u{e714}",
        Command::Submenu(Menu::Speed) => "\u{ec57}",
        Command::OpenFiles => "\u{e8e5}",
        Command::OpenFolder => "\u{e8b7}",
        Command::OpenNetwork => "\u{e774}",
        Command::OpenDvd => "\u{e958}",
        Command::OpenRecent(_) | Command::Submenu(Menu::Recent) => "\u{e81c}",
        Command::PlayPause if playing => "\u{e769}",
        Command::PlayPause | Command::PlayLibraryCard(_) => "\u{e768}",
        Command::Playlist(_, crate::PlaylistAction::Play) => "\u{e768}",
        Command::Playlist(_, crate::PlaylistAction::Enqueue) => "\u{e90b}",
        Command::Playlist(_, crate::PlaylistAction::AddFiles) => "\u{e710}",
        Command::QueueLibraryCard(_, true) => "\u{e93f}",
        Command::QueueLibraryCard(_, false) | Command::QueueSelection(false) => "\u{e90b}",
        Command::Native(Action::Stop, _) => "\u{e71a}",
        Command::Native(Action::Mute, _) => "\u{e74f}",
        Command::Native(Action::Back10, _) => "\u{ed3c}",
        Command::Native(Action::Forward30, _) => "\u{ed3d}",
        Command::Previous => "\u{e892}",
        Command::Next => "\u{e893}",
        Command::SaveSnapshot => "\u{e722}",
        Command::SubtitleFile | Command::Submenu(Menu::SubtitleTracks) => "\u{ed1e}",
        Command::Fullscreen => "\u{e740}",
        Command::Mini => "\u{ee49}",
        Command::Properties | Command::BugReports => "\u{e946}",
        Command::CreatePlaylist(_) => "\u{e710}",
        _ => return None,
    })
}

fn menu_popups(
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
        // The nonactivating popups leave keyboard focus on the player. Keep its
        // focus handle in this window's dispatch tree while the rows live outside it.
        return vec![div().id("owned-flyout-focus").track_focus(&view.menu_focus)
            .absolute().size(px(0.0)).into_any_element()];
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
        menu_bar::HEADINGS.iter().take_while(|h| h.menu != anchor).fold(menu_bar::FIRST_HEADING_X, |x, h| x + h.width)
    } else {
        MENU_INSET
    };
    // Alt accelerators can open an individual title menu with the bar collapsed.
    let trigger = if title_menu && !expanded {
        let visible_anchor = Menu::TitleOverflow;
        menu_anchor_bounds(view, visible_anchor, window)
    } else {
        menu_anchor_bounds(view, anchor, window)
    };
    let card = matches!(anchor, Menu::LibraryCard(_) | Menu::Playlist(_));
    let viewport = Bounds::new(point(px(0.0), px(0.0)), size(px(width), px(height)));
    let work = if card {
        let Some(trigger) = trigger else { return Vec::new() };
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
    // The 19.9 s recording gives a 216-pixel face, one border pixel on each
    // side and four clear pixels above the 32-pixel ellipsis at 96 DPI.
    let preferred_width = if card { 218.0 } else if transport {
        crate::transport_flyout::width(view, anchor, window)
    } else { 250.0 };
    let menu_width = preferred_width.min(full_width);
    if menu_width == 0.0 || full_height == 0.0 {
        return Vec::new();
    }
    let gap = if card { 4.0 } else { 3.0 };
    let below = trigger.map_or(if title_menu { TITLE_HEIGHT } else { 92.0 }, |bounds| {
        f32::from(bounds.bottom()) + gap
    });
    let above = trigger.map_or(height - layout.footer_height as f32, |bounds| {
        f32::from(bounds.top()) - gap
    });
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
        let crate::OpenPane { menu: group, selected, generation, opened_at } = pane;
        let menu_width = if transport { crate::transport_flyout::width(view,group,window)
            .min(full_width) } else { menu_width };
        let right_edge = x_max - menu_width;
        let rows = menu_rows(view, group, window.is_fullscreen());
        let row_height = if group == Menu::Open {
            OPEN_MENU_ROW
        } else {
            MENU_ROW
        };
        let divider_count = rows
            .iter()
            .filter(|item| item.separator)
            .count();
        let requested =
            rows.len().max(1) as f32 * row_height + divider_count as f32 * divider_height + 2.0 * vertical_inset;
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
            top = preferred_top.clamp(
                y_min,
                (y_max - panel_height).max(y_min),
            );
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
                // Keep the submenu inside narrow windows and give it its own
                // explicit return action where two panels cannot sit abreast.
                panels.clear();
                left = left.clamp(x_min, right_edge.max(x_min));
                used_left = left;
                used_right = left + menu_width;
            }
            has_back_button = panels.is_empty();
            panel_height =
                (requested + if has_back_button { MENU_ROW } else { 0.0 }).min(full_height);
            let row_top = top + previous_row_top;
            top = row_top.clamp(
                y_min,
                (y_max - panel_height).max(y_min),
            );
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
        let rect = Bounds::new(point(px(left), px(top)), size(px(menu_width), px(panel_height)));
        let spec = crate::transport_flyout::Panel { group, depth, generation, selected, opened_at,
            below: below_anchor, back: has_back_button, full: window.is_fullscreen() };
        panels.push(paint_flyout_panel(view, &spec, rect, false, window, cx));
    }
    panels
}

pub(super) fn paint_flyout_panel(view: &MediaApp, spec: &crate::transport_flyout::Panel,
    rect: Bounds<gpui::Pixels>, _backdrop: bool, window: &Window, cx: &Context<MediaApp>) -> AnyElement {
    let group = spec.group;
    let transport = view.menu_anchor().is_some_and(crate::transport_flyout::is_root);
    let depth = spec.depth;
    let generation = spec.generation;
    let selected = spec.selected;
    let has_back_button = spec.back;
    let menu = view.menu.unwrap_or(group);
    let palette = view.palette();
    let material = menu_bar::Material::for_view(view, palette);
    let dark_transport = transport && dark_linear_transport(view, palette);
    let rows = menu_rows(view, group, spec.full);
    let icon_for = |command| match (group, command) {
        // Media Player icon font bindings from the original native More flyout.
        (Menu::Overflow, Command::Equalizer) => Some("\u{e9e9}"),
        (Menu::Overflow, Command::Submenu(Menu::Speed)) => Some("\u{ec4a}"),
        _ => menu_icon(command, view.state.playing()),
    };
    let icon_column = group != Menu::Languages && rows.iter().any(|item| item.checked || icon_for(item.action).is_some());
    let row_height = if group == Menu::Open { OPEN_MENU_ROW } else { MENU_ROW };
    let scroll = view.menu_scroll(group);
    let menu_width = f32::from(rect.size.width);
    let panel_height = f32::from(rect.size.height);
    let menu_name = if depth > 0 {
        let Some(parent) = view.menu_parents.get(depth-1) else { return div().into_any_element() };
        menu_rows(view,parent.menu,spec.full).get(parent.row).map(|r|r.label.clone())
    } else {
        match group { Menu::Overflow => Some("More options".into()), Menu::Languages => Some("Languages and subtitles".into()),
                _ => menu_bar::heading(group).map(|i| menu_bar::HEADINGS[i].label.into()) }
    };
    let panel = flyout_surface(
        div()
            .id(("popup", depth))
            .role(Role::Menu)
            .when_some(menu_name, |panel,name| panel.aria_label(name))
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
            .px(px(4.0)).py(px(if transport {1.0} else {4.0}))
            .flex()
            .flex_col()
            .text_size(px(14.0))
            .when(palette.high_contrast, |panel| panel.text_color(rgb(palette.menu_text)))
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
                        .text_color(rgb(if palette.high_contrast { palette.menu_text } else { palette.muted }))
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
                    .when(matches!(group, Menu::AudioTracks|Menu::SubtitleTracks), |list| {
                        list.on_scroll(cx.listener(move |view,_,_,_| view.track_menu_navigated(group)))
                    })
                    .flex()
                    .flex_col()
                    .children(rows.into_iter().enumerate().map(
                        |(index, item)| {
                            let enabled = item.enabled();
                            let MenuEntry { label, shortcut: keys, action: command, separator: has_separator,
                                checked, role, disabled, .. } = item;
                            let opens_submenu = role == MenuRole::Submenu;
                            let choice = matches!(command, Command::SelectTrack(..) | Command::CaptionStyle(_));
                            let icon = if checked && (!choice || matches!(group, Menu::AudioTracks | Menu::SubtitleTracks)) {
                                Some("\u{e73e}")
                            } else {
                                icon_for(command)
                            };
                            let description =
                                (group == Menu::Open).then(|| open_menu_help(command));
                            let hovered_in_group = view.menu_bar.hot_row.filter(|(menu, _)| *menu == group);
                            let highlighted = hovered_in_group.map_or(selected == Some(index), |(_, row)| row == index);
                            let filled = highlighted || (group == Menu::Languages && checked && choice);
                            let row_ink = if !enabled { palette.disabled_text } else if filled { palette.accent_ink } else { palette.menu_text };
                            let detail_ink = if palette.high_contrast { row_ink } else { palette.muted };
                            let mark_ink = if palette.high_contrast { row_ink } else { palette.accent };
                            div()
                                .flex_none()
                                .when(has_separator, |row| {
                                    row.child(
                                        div()
                                            .mx(px(6.0))
                                            .my(px(if transport {1.0} else {3.0}))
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
                                    .when(palette.high_contrast, |item| item.opacity(1.0).text_color(rgb(row_ink)))
                                    .when(group == menu && selected == Some(index), |row| row.aria_active_descendant())
                                    .when(role == MenuRole::Choice, |item| item.role(Role::MenuItemRadio))
                                    .when(matches!(role, MenuRole::Choice | MenuRole::Toggle), |item| {
                                        item.aria_toggled(
                                            if checked {
                                                gpui::Toggled::True
                                            } else {
                                                gpui::Toggled::False
                                            },
                                        )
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
                                                crate::transport_flyout::hover(app, group, index, generation, opens_submenu, window, cx);
                                                cx.stop_propagation();
                                            }
                                        })).active(move |style| style.text_color(rgb(detail_ink)))
                                            .focus_visible(move |style| {
                                                style.border_1().border_color(rgb(if palette.high_contrast { row_ink } else { palette.text }))
                                            })
                                    })
                                    .when(filled, |row| {
                                        row.child(menu_bar::highlight(palette,material,cx))
                                    })
                                    .when(group == Menu::Languages && checked && choice, |row| {
                                        row.child(div().absolute().left(px(0.0)).top(px(8.0))
                                            .w(px(3.0)).h(px(16.0)).rounded(px(2.0)).bg(rgb(mark_ink)))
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
                                                .when(checked && choice && !matches!(group, Menu::AudioTracks | Menu::SubtitleTracks), |column| {
                                                    column.child(
                                                        div()
                                                            .w(px(3.0))
                                                            .h(px(16.0))
                                                            .rounded(px(2.0))
                                                            .bg(rgb(mark_ink)),
                                                    )
                                                })
                                                .when(checked, |icon| {
                                                    icon.text_color(rgb(mark_ink))
                                                })
                                                .when_some(icon, |column, icon| {
                                                    column.child(if group == Menu::Overflow { glyph(icon, 16.0) } else { system_glyph(icon, 16.0) })
                                                }),
                                        )
                                    })
                                    .child(
                                        div()
                                            .min_w(px(0.0))
                                            .flex_1()
                                            .flex()
                                            .flex_col()
                                            .child(menu_bar::label_ink(div().truncate().child(label), highlighted && !palette.high_contrast, cx))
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
                                    // An empty trailing flex item still adds a 10-DIP gap.
                                    // Tracks need only their check column and full label.
                                    .when(!matches!(group, Menu::AudioTracks | Menu::SubtitleTracks)
                                        && (group != Menu::Languages || opens_submenu), |row| row.child(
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
                                    )),
                                )
                        },
                    )),
            ),
        palette,
    );
    menu_bar::reveal(panel.bg(material.panel).border_color(material.outline), rect, spec.below,
        spec.opened_at, window, cx)
}

fn volume_popup(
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
    // Keep the same opening clock through pointer, keyboard and media updates.
    let (rise, opacity) = if cx.reduce_motion() {
        (0.0, 1.0)
    } else {
        const RISE: [f32; 15] = [10.0, 8.0, 6.05, 4.8, 3.75, 2.1, 1.75, 1.15, 1.15, 1.0, 0.75, 0.5, 0.2, 0.1, 0.0];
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
    // In the 96 DPI reference, the rail starts one pixel later and the knob travels
    // 162 pixels across a 180-pixel slider between the recorded 0 and 100 positions.
    let offset = if zest_hdr { 1.0 } else { 0.0 };
    let inset = 10.0 - offset;
    let travel = rail - 2.0 * inset;
    let volume = view.displayed_volume().clamp(0, 100);
    let played = inset + volume as f32 / 100.0 * travel;
    let dragging = view.volume_grab_offset.is_some();
    let muted = view.state.muted();
    // The recorded four-pixel rail has a slightly higher blue code than the solid Zest knob.
    // Pointer-over and pressed reveal the neutral track beneath the accent.
    let fill = if zest_hdr {
        if dragging { rgba((palette.accent << 8) | 0xcc) } else { rgb(0xff8236) }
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
                if phase.bubble() && event.button == MouseButton::Left && hitbox.is_hovered(window) {
                    let _ = down.update(cx, |view, cx| {
                        let thumb = inset + view.displayed_volume() as f32 * 0.01 * travel;
                        let dx = f32::from(event.position.x - bounds.left()) - thumb;
                        let dy = f32::from(event.position.y - bounds.center().y);
                        // Grabbing the edge of the circular thumb keeps that
                        // point under the mouse. A track press jumps directly.
                        let offset = if dx * dx + dy * dy <= 100.0 { dx } else { 0.0 };
                        view.volume_grab_offset = Some(offset);
                        view.set_volume(at(event.position.x, offset), cx);
                        cx.notify();
                    });
                }
            });
            // Windows already captures the button for this HWND. Follow its
            // moves throughout the whole gesture, including outside the flyout.
            let motion = handle.clone();
            window.on_mouse_event(move |event: &gpui::MouseMoveEvent, phase, _, cx| {
                if phase.capture() {
                    let _ = motion.update(cx, |view, cx| {
                        if let Some(offset) = view.volume_grab_offset
                            && event.pressed_button == Some(MouseButton::Left) {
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
    ).absolute().inset_0();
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
                    track.group_hover("volume-slider", |style| style.bg(rgba((palette.accent << 8) | 0xe6)))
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
                ui_button(
                    "volume-mute",
                    if muted { "Unmute" } else { "Mute" },
                    Command::Native(Action::Mute, f64::from(!muted)),
                    view.current.is_some(),
                    cx,
                )
                .mx(px(12.0))
                .size(px(36.0))
                .flex_none()
                .child(glyph(
                    if muted { "\u{e74f}" } else { "\u{e767}" },
                    16.0,
                )),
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
    .when(dark_linear_transport(view, palette), |panel| panel.bg(rgb(0x2e2e2e)))
    .opacity(opacity)
}

fn entry_dialog(
    view: &MediaApp,
    entry: &Entry,
    height: f32,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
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
    crate::dialogs::layer("entry-modal")
        .child(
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
) -> Stateful<Div> {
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
            gpui::canvas(
                move |bounds, _, _| measure.set(Some(bounds)),
                |_, (), _, _| {},
            )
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
                            + ((EQ_PLOT_HEIGHT - 2.0 * EQ_THUMB_INSET) * tick as f32
                                / 4.0)))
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

fn equalizer_dialog(
    view: &MediaApp,
    editor: &EqualizerPanel,
    height: f32,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let enabled = editor.settings.enabled != 0;
    let palette = view.palette();
    let editable = !editor.pending;
    let flat = editor.settings.preamp == 0 && editor.settings.bands.iter().all(|gain| *gain == 0);
    let limit = editor.band_limit();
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
                    + (EQ_PLOT_HEIGHT - 2.0 * EQ_THUMB_INSET) * tick as f32
                        / 4.0))
                .text_size(px(10.0))
                .text_color(rgb(palette.muted))
                .child(format!("{db:+} dB"))
        }));
    let chart = div()
        .id("equalizer-chart")
        .overflow_x_scroll()
        .flex_none()
        .child(
            div()
                .flex()
                .min_w(px(522.0))
                .items_start()
                .child(scale)
                .children(
                    EQ_FREQUENCIES
                        .into_iter()
                        .enumerate()
                        .map(|(index, label)| {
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
                        }),
                ),
        );
    let header = div()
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
            ui_button(
                "eq-enabled",
                "Enable equalizer",
                Command::EqToggle,
                editable,
                cx,
            )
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
                    .border_color(if enabled { rgb(palette.accent) } else { rgb(palette.muted) })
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
        );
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
                        .child(
                            ui_button("eq-flat", "Flat", Command::EqReset, editable, cx)
                                .child("Flat"),
                        )
                        .child(
                            ui_button("eq-custom", "Custom", Command::EqPreset, editable, cx)
                                .child("Custom"),
                        )
                }),
        );
    let linked = ui_button(
        "eq-link",
        "Move nearby sliders together",
        Command::EqLink,
        editable,
        cx,
    )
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
                check.bg(rgb(palette.accent)).text_color(rgb(palette.accent_ink)).child("✓")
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
    crate::dialogs::layer("equalizer-modal")
        .child(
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
                        .child(header)
                        .child(presets)
                        .child(chart)
                        .child(linked)
                        .child(advanced)
                        .when(editor.error, |body| {
                            body.child(
                                div()
                                    .text_color(rgb(if palette.high_contrast { palette.text } else if palette.light { 0x99230c } else { 0xffa99b }))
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
                                .child(if editor.pending {
                                    "Applying…"
                                } else {
                                    "Apply"
                                }),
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
    // Place from the previous prepaint, then let this frame's virtualized rows
    // publish their anchors. Keep the open row for the geometry-change check.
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
        .on_modifiers_changed(cx.listener(|view, event: &gpui::ModifiersChangedEvent, window, cx| {
            let mods = event.modifiers;
            if !view.now_playing || view.entry.is_some() || view.open_media.is_some() || view.equalizer.is_some() || view.properties.is_some() || view.picker_open || !window.is_window_active() {
                view.menu_bar.alt_pending = false;
            } else if mods.alt {
                view.menu_bar.alt_pending = !mods.control && !mods.shift && !mods.platform;
            } else if std::mem::take(&mut view.menu_bar.alt_pending) {
                view.chrome_keyboard = true;
                view.chrome_activity = true;
                view.focus_menu_start(window,cx);
            }
            cx.notify();
        }))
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
            root.child(library(view, layout, width, height, window, cx))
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
        .when(menu_bar::showing_key_tips(view, window), |root| root.child(menu_bar::key_tips(view)))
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
                    .id("session-error").role(Role::Alert).aria_label(error.clone())
                    .block_mouse_except_scroll().flex().items_center().gap(px(8.0))
                    .absolute()
                    .top(px(TITLE_HEIGHT + 8.0))
                    .left(px(16.0))
                    .right(px(16.0))
                    .pl(px(12.0)).pr(px(4.0)).py(px(4.0))
                    .bg(rgb(fill)).text_color(rgb(text))
                    .when(palette.high_contrast, |panel| panel.border_1().border_color(rgb(text)))
                    .rounded(px(5.0))
                    .child(div().flex_1().min_w(px(0.0)).overflow_hidden().child(error))
                    .child(ui_button("dismiss-error", "Dismiss error", Command::DismissError, true, cx)
                        .flex_none().w(px(32.0)).text_color(rgb(text)).child(dismiss_mark(text))),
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
            root.child(fade_in(crate::open_media::render(view, panel, height, width, cx), "open-media-animation", cx))
        })
        .when_some(view.entry.as_ref().filter(|_| view.open_media.is_none()), |root, entry| {
            root.child(fade_in(
                entry_dialog(view, entry, height, cx),
                ("entry-animation", entry.generation),
                cx,
            ))
        })
        .when_some(view.equalizer.as_ref(), |root, equalizer| {
            root.child(fade_in(
                equalizer_dialog(view, equalizer, height, cx),
                "equalizer-animation",
                cx,
            ))
        })
        .when_some(view.properties.as_ref(), |root, info| {
            root.child(fade_in(crate::dialogs::properties(view, info, height, cx), "properties-animation", cx))
        })
}

#[cfg(test)]
mod menu_policy_tests {
    use super::*;

    fn playing(engine: Engine) -> PlaybackMenu {
        PlaybackMenu {
            generation: 12, engine, media: true, queued: false, ready: true,
            opening: false, seek: true, video: true, disc: false,
        }
    }

    fn entry(menu: Menu, action: Command, session: u64, state: PlaybackMenu, bits: u32) -> MenuEntry {
        let mut row = MenuEntry::new(menu, "test", "", action, true);
        row.bind(session, state, |cap| bits & cap as u32 != 0);
        row
    }

    #[test]
    fn no_file_opening_and_retirement_preserve_queue_play_stop_and_replay() {
        let active = playing(Engine::Vlc);
        let stopped = PlaybackMenu { ready: false, seek: false, ..active };
        let empty = PlaybackMenu { media: false, ..stopped };
        let opening = PlaybackMenu { opening: true, ..stopped };
        let queued = PlaybackMenu { queued: true, ..empty };
        let stop = Command::Native(Action::Stop, 0.0);
        let accepts = |state: PlaybackMenu, action| state.blocked(action, |_| true).is_none();
        assert!(!accepts(empty, Command::PlayPause));
        assert!(accepts(queued, Command::PlayPause));
        assert!(accepts(stopped, Command::PlayPause));
        assert!(!accepts(opening, Command::PlayPause));
        assert!(accepts(opening, stop));
        assert!(!accepts(stopped, stop));
        for state in [empty, opening, stopped, queued] {
            for action in [Command::VolumeDelta(-5), Command::VolumeDelta(5), Command::Equalizer, Command::SaveSnapshot, Command::SubtitleFile,
                Command::Submenu(Menu::Speed), Command::Native(Action::Rate, 1.25),
                Command::Native(Action::NextFrame, 0.0), Command::Rtx(12, true),
                Command::Native(Action::RendererSettings, 0.0), Command::GoTo,
                Command::SelectTrack(12, Action::AudioTrack, 9)]
            {
                assert!(!accepts(state, action));
            }
        }
    }

    #[test]
    fn title_overflow_and_direct_dispatch_agree_on_ready_state_capabilities() {
        for engine in [Engine::Vlc, Engine::MpcNative] {
            assert!(playing(engine).blocked(Command::VolumeDelta(5), |_| true).is_none());
            assert!(playing(engine).blocked(Command::VolumeDelta(-5), |_| true).is_none());
        }
        // Playing and paused have the same ready predicate. Rate and seek
        // remain distinct from optional backend capability flags.
        let state = playing(Engine::Vlc);
        for (command, feature) in [
            (Command::Equalizer, Capability::Equalizer),
            (Command::Native(Action::RendererSettings, 0.0), Capability::RendererSettings),
            (Command::Native(Action::NextFrame, 0.0), Capability::FrameStep),
            (Command::SubtitleFile, Capability::ExternalSubtitles),
            (Command::SaveSnapshot, Capability::Snapshot),
            (Command::Submenu(Menu::Chapters), Capability::Chapters),
        ] {
            for bits in [0, feature as u32] {
                let direct = state.blocked(command, |cap| bits & cap as u32 != 0).is_none();
                assert_eq!(direct, bits != 0);
                for menu in [Menu::Overflow, Menu::Video, Menu::Tools, Menu::Playback] {
                    let row = entry(menu, command, 12, state, bits);
                    assert_eq!(row.enabled(), direct);
                    assert_eq!(row.invocation(12).is_some(), direct);
                    assert!(row.invocation(13).is_none());
                }
            }
        }
        let audio = PlaybackMenu { video: false, ..state };
        assert!(audio.blocked(Command::Native(Action::RendererSettings, 0.0), |_| true).is_some());
        assert!(state.blocked(Command::Native(Action::Rate, 1.5), |_| false).is_none());
        assert!(state.blocked(Command::Native(Action::Back10, 0.0), |_| false).is_none());
    }

    #[test]
    fn vsr_requires_current_session_hardware_support_and_a_compatible_renderer() {
        assert!(matches!(vsr_toggle(12, false, false), Command::Rtx(12, true)));
        assert!(matches!(vsr_toggle(12, false, true), Command::Rtx(12, false)));
        assert!(matches!(vsr_toggle(12, true, true), Command::Rtx(12, false)));
        assert!(matches!(vsr_toggle(12, true, false), Command::Rtx(12, false)));
        for engine in Engine::ALL {
            let state = playing(engine);
            for enabled in [false, true] {
                let action = Command::Rtx(12, enabled);
                let bits = Capability::RtxAvailable as u32;
                let row = entry(Menu::Video, action, 12, state, bits);
                assert!(row.role == MenuRole::Toggle);
                assert_eq!(row.enabled(), engine != Engine::Mpc);
                assert!(row.invocation(13).is_none());
                assert!(!entry(Menu::Video, action, 12, state, 0).enabled());
                assert!(!entry(Menu::Video, action, 11, state, bits).enabled());
                assert!(!entry(Menu::Video, Command::Rtx(11, enabled), 12, state, bits).enabled());
            }
        }
    }

    #[test]
    fn disabled_rows_and_session_snapshots_cannot_be_revived_by_capabilities() {
        let state = playing(Engine::MpcNative);
        let action = Command::SelectTrack(12, Action::SubtitleTrack, -1);
        let mut off = MenuEntry::new(Menu::SubtitleTracks, "Off", "", action, false).checked(true);
        off.bind(12, state, |_| true);
        assert!(off.checked && off.role == MenuRole::Choice && off.shortcut.is_empty());
        assert!(off.invocation(12).is_none());
        for action in [
            action, Command::Navigate(NavigationKind::VideoTrack, 5),
            Command::TimingDelay(DelayTarget::Subtitle, -50), Command::SeekBookmark(23.0),
        ] {
            assert!(!entry(Menu::Playback, action, 11, state, u32::MAX).enabled());
            assert!(entry(Menu::Playback, action, 12, state, u32::MAX).invocation(13).is_none());
        }
        assert!(!entry(Menu::Audio, Command::EnterDelay(DelayTarget::Audio), 12, state, u32::MAX).enabled());
        assert!(entry(Menu::Subtitle, Command::EnterDelay(DelayTarget::Subtitle), 12, state, u32::MAX).enabled());
        assert!(entry(Menu::Media, Command::OpenFiles, 11, state, 0).enabled());
    }
}

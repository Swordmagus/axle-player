use std::time::{Duration, Instant};

use gpui::{
    Animation, AnimationExt, AnyElement, Bounds, Context, Div, FocusHandle, KeyDownEvent, Pixels,
    Role, Stateful, Window, div, prelude::*, px, rgb, rgba,
};

use crate::{Command, MediaApp, Menu, TITLE_HEIGHT, appearance::Palette, controls};

pub(super) const FIRST_HEADING_X: f32 = 176.0;
const CAPTION_BUTTONS_WIDTH: f32 = 3.0 * 46.0;
const DRAG_SPACE: f32 = 64.0;

pub(super) struct Heading {
    pub menu: Menu,
    pub label: &'static str,
    pub width: f32,
    shortcut: &'static str,
}

pub(super) const HEADINGS: [Heading; 6] = [
    Heading {
        menu: Menu::Media,
        label: "Media",
        width: 54.0,
        shortcut: "Alt+M",
    },
    Heading {
        menu: Menu::Playback,
        label: "Playback",
        width: 68.0,
        shortcut: "Alt+P",
    },
    Heading {
        menu: Menu::Audio,
        label: "Audio",
        width: 52.0,
        shortcut: "Alt+A",
    },
    Heading {
        menu: Menu::Video,
        label: "Video",
        width: 53.0,
        shortcut: "Alt+V",
    },
    Heading {
        menu: Menu::Subtitle,
        label: "Subtitle",
        width: 63.0,
        shortcut: "Alt+S",
    },
    Heading {
        menu: Menu::View,
        label: "View",
        width: 44.0,
        shortcut: "Alt+W",
    },
];

pub(super) fn heading(menu: Menu) -> Option<usize> {
    HEADINGS.iter().position(|h| h.menu == menu)
}

pub(super) fn shortcut(key: &str) -> Option<Menu> {
    HEADINGS
        .iter()
        .find(|h| h.shortcut[4..].eq_ignore_ascii_case(key))
        .map(|h| h.menu)
}

pub(super) struct BarState {
    pub focus: [FocusHandle; HEADINGS.len()],
    return_to: Option<FocusHandle>,
    pub hot_heading: Option<Menu>,
    pub hot_row: Option<(Menu, usize)>,
    pub hover_timer: Option<gpui::Task<()>>,
    pub alt_pending: bool,
}

impl BarState {
    pub fn new(cx: &Context<MediaApp>) -> Self {
        Self {
            focus: std::array::from_fn(|_| cx.focus_handle()),
            return_to: None,
            hot_heading: None,
            hot_row: None,
            hover_timer: None,
            alt_pending: false,
        }
    }

    pub fn clear_row_hover(&mut self) {
        self.hot_row = None;
        self.hover_timer = None;
    }
}

impl MediaApp {
    pub(super) fn expanded_menu_bar(&self, window: &Window) -> bool {
        self.now_playing
            && self.show_menu_bar
            && !window.is_fullscreen()
            && !self.mini_player(false)
            && f32::from(window.viewport_size().width)
                >= FIRST_HEADING_X + HEADINGS.iter().map(|h| h.width).sum::<f32>()
                    + CAPTION_BUTTONS_WIDTH + DRAG_SPACE
    }

    fn focus_heading(&mut self, index: usize, window: &mut Window, cx: &mut Context<Self>) {
        if self.menu_bar.return_to.is_none() {
            self.menu_bar.return_to = window
                .focused(cx)
                .filter(|handle| !self.menu_bar.focus.iter().any(|heading| heading == handle));
        }
        window.focus(&self.menu_bar.focus[index], cx);
    }

    // All six headings share one menu-bar session. Replacing its root while it
    // is open must not pull the new rows back under the title bar. A child has
    // its own entrance, so recover the original root clock when a child is open.
    fn sibling_entrance(&self, next: Menu) -> Option<Instant> {
        let root = self.menu_anchor()?;
        (root.in_titlebar() && next.in_titlebar() && root != next).then(|| {
            self.menu_parents
                .first()
                .map_or(self.menu_opened_at, |parent| parent.opened_at)
        })
    }

    fn toggle_heading(&mut self, menu: Menu, window: &mut Window, cx: &mut Context<Self>) {
        let entrance = self.sibling_entrance(menu);
        self.command(Command::ToggleMenu(menu), window, cx);
        if self.menu == Some(menu)
            && let Some(start) = entrance
        {
            self.menu_opened_at = start;
        }
    }

    pub(super) fn open_keyboard_heading(
        &mut self,
        menu: Menu,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let visible_heading = heading(menu).filter(|_| self.expanded_menu_bar(window));
        if self.menu.is_none()
            && let Some(index) = visible_heading
        {
            self.focus_heading(index, window, cx);
        }
        self.toggle_heading(menu, window, cx);
        if self.menu.is_some()
            && let Some(index) = visible_heading
        {
            self.menu_return_focus = Some(self.menu_bar.focus[index].clone());
        }
        self.select_menu_edge(false, window);
    }

    pub(super) fn focus_menu_start(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let focused_heading = self.menu_bar.focus.iter().any(|h| h.is_focused(window));
        if self.menu.is_some() || focused_heading {
            self.dismiss_menu();
            self.sync_menu_focus(window, cx);
            window.focus(
                &self
                    .menu_bar
                    .return_to
                    .take()
                    .unwrap_or_else(|| self.focus.clone()),
                cx,
            );
        } else if self.expanded_menu_bar(window) {
            self.focus_heading(0, window, cx);
        } else {
            self.command(Command::ToggleMenu(Menu::TitleOverflow), window, cx);
            self.select_menu_edge(false, window);
        }
        cx.notify();
    }

    pub(super) fn select_menu_edge(&mut self, last: bool, window: &Window) {
        if let Some(menu) = self.menu {
            let rows = controls::menu_rows(self, menu, window.is_fullscreen());
            self.menu_index = if last {
                rows.iter().rposition(|r| r.enabled())
            } else {
                rows.iter().position(|r| r.enabled())
            };
            if let Some(i) = self.menu_index {
                self.menu_scroll(menu).scroll_to_item(i);
            }
        }
    }

    pub(super) fn switch_heading(
        &mut self,
        menu: Menu,
        right: bool,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> bool {
        let Some(i) = heading(menu) else { return false };
        let next = adjacent(i, right);
        self.open_keyboard_heading(HEADINGS[next].menu, window, cx);
        true
    }

    pub(super) fn heading_key(
        &mut self,
        event: &KeyDownEvent,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> bool {
        if self.menu.is_some() || !self.expanded_menu_bar(window) {
            return false;
        }
        let Some(i) = self
            .menu_bar
            .focus
            .iter()
            .position(|h| h.is_focused(window))
        else {
            return false;
        };
        let key = event.keystroke.key.as_str();
        match key {
            "left" | "right" => self.focus_heading(adjacent(i, key == "right"), window, cx),
            "home" => self.focus_heading(0, window, cx),
            "end" => self.focus_heading(HEADINGS.len() - 1, window, cx),
            "escape" => {
                window.focus(
                    &self
                        .menu_bar
                        .return_to
                        .take()
                        .unwrap_or_else(|| self.focus.clone()),
                    cx,
                );
            }
            "down" | "up" | "enter" | "space" => {
                self.toggle_heading(HEADINGS[i].menu, window, cx);
                self.select_menu_edge(key == "up", window);
            }
            "tab" => {
                self.menu_bar.return_to = None;
                return false;
            }
            _ => {
                let Some(menu) = shortcut(key) else {
                    return false;
                };
                self.open_keyboard_heading(menu, window, cx);
            }
        }
        cx.stop_propagation();
        cx.notify();
        true
    }
}

fn adjacent(index: usize, right: bool) -> usize {
    (index + if right { 1 } else { HEADINGS.len() - 1 }) % HEADINGS.len()
}

// Fast-out curve used by the extracted WinUI control transitions (0,0,0,1).
fn ease(t: f32) -> f32 {
    let u = t.cbrt();
    u * u * (3.0 - 2.0 * u)
}

#[derive(Clone, Copy)]
pub(super) struct Material {
    pub panel: gpui::Rgba,
    pub outline: gpui::Rgba,
    pub divider: gpui::Rgba,
    pub(super) hover: gpui::Rgba,
}

impl Material {
    pub fn for_view(view: &MediaApp, palette: Palette) -> Self {
        if !palette.light
            && !palette.high_contrast
            && gpui_windows::uses_linear_composition(view.hwnd)
        {
            // Original context flyout at 21.5 s on the 240-nit desktop.
            // Normal rows span 7–8.5 nits. Hover adds 2.4 nits; the selected
            // parent and submenu dividers add about 4 nits in linear light.
            return Self {
                panel: rgb(0x313133),
                outline: rgba(0x00000054),
                divider: rgba(0xf0f0f005),
                hover: rgba(0xf0f0f003),
            };
        }
        Self {
            panel: rgb(palette.popup),
            outline: rgba(palette.border),
            divider: rgba(palette.border),
            hover: rgba(palette.hover),
        }
    }
}

fn highlight_surface(palette: Palette, material: Material) -> Div {
    div()
        .absolute()
        .inset_0()
        .rounded(px(4.0))
        .bg(material.hover)
        .when(palette.high_contrast, |layer| {
            layer.border_1().border_color(rgb(palette.accent_ink))
        })
}

pub(super) fn highlight(
    palette: Palette,
    material: Material,
    cx: &Context<MediaApp>,
) -> AnyElement {
    let surface = highlight_surface(palette, material);
    if palette.high_contrast || cx.reduce_motion() {
        return surface.into_any_element();
    }
    surface
        .with_animation(
            "menu-highlight",
            Animation::new(Duration::from_millis(83)).with_easing(ease),
            |fill, t| fill.opacity(t),
        )
        .into_any_element()
}

pub(super) fn label_ink(label: Div, highlighted: bool, cx: &Context<MediaApp>) -> AnyElement {
    if !highlighted || cx.reduce_motion() {
        return label.into_any_element();
    }
    label
        .with_animation(
            "menu-ink",
            Animation::new(Duration::from_millis(83)).with_easing(ease),
            |text, t| text.opacity(0.78 + 0.22 * t),
        )
        .into_any_element()
}

// Distances from the settled text in the reference recording's 60 Hz menu entrance.
// The first visible sample is 72 px. Short submenus use a proportionally shorter trip.
const REVEAL_REMAINING: [f32; 15] = [
    96.0, 72.0, 55.0, 42.0, 33.0, 26.0, 20.0, 15.0, 12.0, 8.0, 6.0, 4.0, 2.0, 1.0, 0.0,
];

fn reveal_offset(elapsed: Duration, height: f32) -> f32 {
    let sample = elapsed.as_secs_f32() * 60.0;
    let first = sample as usize;
    if first >= REVEAL_REMAINING.len() - 1 {
        return 0.0;
    }
    let from = REVEAL_REMAINING[first];
    let to = REVEAL_REMAINING[first + 1];
    (from + (to - from) * sample.fract()) * (height * (2.0 / 3.0)).min(96.0) / 96.0
}

pub(super) fn reveal(
    panel: Stateful<Div>,
    bounds: Bounds<Pixels>,
    below_anchor: bool,
    opened_at: Instant,
    window: &Window,
    cx: &Context<MediaApp>,
) -> AnyElement {
    let offset = if cx.reduce_motion() {
        0.0
    } else {
        reveal_offset(opened_at.elapsed(), f32::from(bounds.size.height))
    };
    if offset > 0.0 {
        window.request_animation_frame();
    }
    // The original's trigger-facing edge stays stationary as the matte and labels
    // move together. Leave space for the shadow at the other three edges.
    let shadow = px(24.0);
    let headroom = if below_anchor { px(0.0) } else { shadow };
    div()
        .absolute()
        .left(bounds.left() - shadow)
        .top(bounds.top() - headroom)
        .w(bounds.size.width + shadow * 2.0)
        .h(bounds.size.height + shadow)
        .when(offset > 0.0, |clip| clip.overflow_hidden())
        .child(panel.left(shadow).top(headroom + px(if below_anchor { -offset } else { offset })))
        .into_any_element()
}

pub(super) fn compact_button(view: &MediaApp, cx: &Context<MediaApp>) -> Stateful<Div> {
    controls::track_menu_anchor(
        controls::menu_toggle(
            controls::ui_button(
                "menus",
                "Menus",
                Command::ToggleMenu(Menu::TitleOverflow),
                true,
                cx,
            )
            .size(px(32.0))
            .aria_keyshortcuts("F10 Alt+R")
            .child(controls::glyph("\u{e712}", 16.0)),
            view,
            Menu::TitleOverflow,
            cx,
        ),
        view,
        Menu::TitleOverflow,
    )
}

pub(super) fn showing_key_tips(view: &MediaApp, window: &Window) -> bool {
    view.expanded_menu_bar(window) && window.is_window_active()
        && (view.menu_bar.alt_pending
            || (view.menu.is_none() && view.chrome_keyboard
                && view.menu_bar.focus.iter().any(|handle| handle.is_focused(window))))
}

pub(super) fn key_tips(view: &MediaApp) -> Div {
    let palette = view.palette();
    let bg = if palette.high_contrast { palette.popup } else if palette.light { 0xe6e6e6 } else { 0x767676 };
    let fg = if palette.high_contrast { palette.menu_text } else if palette.light { palette.text } else { 0xffffff };
    let mut left = FIRST_HEADING_X;
    let tips = HEADINGS.iter().zip([19.0, 15.0, 16.0, 16.0, 15.0, 20.0]).map(|(heading, width)| {
        let x = left + (heading.width - width) / 2.0;
        left += heading.width;
        let letter = &heading.shortcut[4..];
        div().id(heading.shortcut)
            .role(Role::Tooltip).aria_label(format!("Access key {letter}"))
            .absolute().left(px(x)).top(px(0.0)).w(px(width)).h(px(24.0))
            .flex().items_center().justify_center()
            .text_size(px(12.0)).text_color(rgb(fg)).bg(rgb(bg))
            .when(palette.high_contrast, |tip| tip.border_1().border_color(rgb(fg)))
            .child(letter)
    });
    div().absolute().left(px(0.0)).top(px(TITLE_HEIGHT)).h(px(24.0)).w_full().children(tips)
}

pub(super) fn render(view: &MediaApp, window: &Window, cx: &Context<MediaApp>) -> Stateful<Div> {
    let palette = view.palette();
    let material = Material::for_view(view, palette);
    div()
        .id("playback-menu-bar")
        .role(Role::MenuBar)
        .aria_label("Playback menu bar")
        .h_full()
        .flex_none()
        .flex()
        .items_center()
        .block_mouse_except_scroll()
        .children(HEADINGS.iter().enumerate().map(|(index, h)| {
            let group = h.menu;
            let open = view.menu_anchor() == Some(group);
            let focus = &view.menu_bar.focus[index];
            let marked = open
                || view.menu_bar.hot_heading == Some(group)
                || focus.is_focused(window) && view.chrome_keyboard;
            let label = div().relative().top(px(1.0)).whitespace_nowrap().child(h.label);
            let button = div()
                .id(h.label)
                .role(Role::MenuItem)
                .aria_label(h.label)
                .aria_keyshortcuts(h.shortcut)
                .aria_expanded(open)
                .track_focus(focus)
                .tab_stop(index == 0)
                .relative()
                .h(px(28.0))
                .w(px(h.width))
                .flex_none()
                .rounded(px(4.0))
                .flex()
                .items_center()
                .justify_center()
                .text_size(px(12.0))
                .cursor_pointer()
                .when(marked && palette.high_contrast, |el| el.text_color(rgb(palette.accent_ink)))
                .when(open, |el| el.child(highlight_surface(palette, material)))
                .when(marked && !open, |el| el.child(highlight(palette, material, cx)))
                .active(move |style| style.text_color(rgb(if palette.high_contrast { palette.accent_ink } else { palette.muted })))
                .focus_visible(move |style| style.border_1().border_color(rgb(if marked && palette.high_contrast { palette.accent_ink } else { palette.text })))
                .on_hover(cx.listener(move |app, over: &bool, _, cx| {
                    if *over {
                        app.menu_bar.hot_heading = Some(group);
                        if let Some(start) = app.sibling_entrance(group) {
                            app.hover_title_menu(group, cx);
                            app.menu_opened_at = start;
                            return;
                        }
                    } else if app.menu_bar.hot_heading == Some(group) {
                        app.menu_bar.hot_heading = None;
                    } else {
                        return;
                    }
                    cx.notify();
                }))
                .on_click(cx.listener(move |app, _, window, cx| {
                    app.toggle_heading(group, window, cx)
                }))
                .child(label_ink(label, marked && !open && !palette.high_contrast, cx));
            let button = [
                (gpui::AccessibleAction::Click, None),
                (gpui::AccessibleAction::Expand, Some(true)),
                (gpui::AccessibleAction::Collapse, Some(false)),
            ]
            .into_iter()
            .fold(button, |button, (action, expanded)| {
                let entity = cx.weak_entity();
                button.on_a11y_action(action, move |_, window, cx| {
                    let _ = entity.update(cx, |app, cx| {
                        let open = app.menu_anchor() == Some(group);
                        if expanded.is_none_or(|state| state != open) {
                            app.toggle_heading(group, window, cx);
                        }
                    });
                })
            });
            controls::track_menu_anchor(button, view, group)
        }))
}

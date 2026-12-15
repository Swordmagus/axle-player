//! Keyboard input, menu navigation keys, pointer activity, window appearance, and chrome visibility.
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use std::time::{Duration, Instant};

use gpui::{Context, KeyDownEvent, Window, px};

use crate::{
    Command, MediaApp, Menu, TITLE_HEIGHT,
    appearance::Appearance,
    commands::{CommandContext, CommandRegistry, ShortcutModifiers},
    controls, media_extension, menu_bar,
    playback::{Action, ChromeFrame, DiscAction, Navigation, NavigationKind, TransportLayout},
};

impl MediaApp {
    pub(crate) fn refresh_appearance(&mut self, window: &Window, cx: &mut Context<Self>) {
        let previous = self.appearance;
        self.appearance.update_system(window.appearance());
        let reduced = Appearance::reduce_motion();
        let changed = cx.reduce_motion() != reduced;
        if changed {
            cx.set_reduce_motion(reduced);
        } else if previous != self.appearance {
            cx.refresh_windows();
        }
        self.wake.notify();
    }

    pub(crate) fn menu_key(
        &mut self,
        event: &KeyDownEvent,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> bool {
        let Some(menu) = self.menu else { return false };
        self.menu_bar.clear_row_hover();
        let key = event.keystroke.key.as_str();
        if matches!(key, "up" | "down" | "home" | "end")
            || (key.len() == 1 && key.as_bytes()[0].is_ascii_alphanumeric())
        {
            self.track_menu_navigated(menu);
        }
        if menu == Menu::Volume {
            match key {
                "left" | "down" => self.set_volume(self.displayed_volume() - 5, cx),
                "right" | "up" => self.set_volume(self.displayed_volume() + 5, cx),
                "home" => self.set_volume(0, cx),
                "end" => self.set_volume(100, cx),
                "m" => self.native(Action::Mute, f64::from(!self.state.muted())),
                "escape" => self.dismiss_menu(),
                _ => return false,
            }
            if self.menu.is_none() {
                self.sync_menu_focus(window, cx);
            }
            cx.stop_propagation();
            cx.notify();
            return true;
        }
        let rows = controls::menu_rows(self, menu, window.is_fullscreen());
        if menu == Menu::Open
            && !event.keystroke.modifiers.control
            && !event.keystroke.modifiers.platform
            && let Some(row) = rows
                .iter()
                .position(|item| item.enabled() && item.shortcut.eq_ignore_ascii_case(key))
        {
            self.activate_menu_item(menu, row, window, cx);
            cx.stop_propagation();
            return true;
        }
        let active: Vec<_> = rows
            .iter()
            .enumerate()
            .filter_map(|(i, row)| row.enabled().then_some(i))
            .collect();
        let index = self
            .menu_index
            .and_then(|selected| active.iter().position(|i| *i == selected));
        match key {
            "left" if self.menu_parents.is_empty() && menu.in_titlebar() => {
                self.switch_heading(menu, false, window, cx);
            }
            "escape" | "left" => {
                self.back_menu();
                self.sync_menu_focus(window, cx);
            }
            "up" | "down" | "home" | "end" if !active.is_empty() => {
                let end = active.len() - 1;
                let next = match key {
                    "up" => index.map_or(end, |i| if i == 0 { end } else { i - 1 }),
                    "down" => index.map_or(0, |i| if i == end { 0 } else { i + 1 }),
                    "end" => end,
                    _ => 0,
                };
                self.menu_index = Some(active[next]);
                self.menu_scroll(menu).scroll_to_item(active[next]);
                self.sync_menu_focus(window, cx);
            }
            "right" | "enter" | "space" => {
                if let Some(&row) = index.and_then(|i| active.get(i)).or(active.first()) {
                    let action = rows[row].action;
                    if key != "right" || matches!(action, Command::Submenu(_)) {
                        self.activate_menu_item(menu, row, window, cx);
                        if matches!(action, Command::Submenu(_)) && self.menu_index.is_none() {
                            self.select_menu_edge(false, window);
                        }
                    } else if self.menu_parents.is_empty() {
                        self.switch_heading(menu, true, window, cx);
                    }
                }
            }
            _ if key.len() == 1
                && key.as_bytes()[0].is_ascii_alphanumeric()
                && !event.keystroke.modifiers.control
                && !event.keystroke.modifiers.alt =>
            {
                let next = active
                    .iter()
                    .cycle()
                    .skip(index.map_or(0, |i| i + 1))
                    .take(active.len())
                    .find(|&&i| {
                        rows[i]
                            .label
                            .get(..1)
                            .is_some_and(|c| c.eq_ignore_ascii_case(key))
                    });
                if let Some(&i) = next {
                    self.menu_index = Some(i);
                    self.menu_scroll(menu).scroll_to_item(i);
                }
            }
            _ => return false,
        }
        cx.stop_propagation();
        cx.notify();
        true
    }

    pub(crate) fn key(
        &mut self,
        event: &KeyDownEvent,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.wake.notify();
        let key = event.keystroke.key.as_str();
        if self.disc
            && self.options.trace.is_some()
            && matches!(
                key,
                "up" | "down" | "right" | "left" | "enter" | "home" | "p"
            )
            && self.entry.is_none()
            && self.open_media.is_none()
        {
            self.options.record(&format!(
                "disc key {key} interactive={} menu={}",
                self.disc_keys_enabled(),
                self.navigation.as_ref().is_some_and(Navigation::has_menu)
            ));
        }
        if self.open_media.is_some() {
            self.media_key(event, window, cx);
            return;
        }
        if key == "escape" && self.scrub.as_ref().is_some_and(|s| s.held) {
            self.cancel_scrub(cx);
            cx.stop_propagation();
            return;
        }
        if self.properties.is_some() {
            let reports = self.reports_open();
            match key {
                "tab" if reports && !self.report_folder_focus.is_focused(window) => {
                    window.focus(&self.report_folder_focus, cx)
                }
                "enter" | "space"
                    if reports
                        && self.report_folder_focus.is_focused(window)
                        && !event.is_held =>
                {
                    self.command(Command::OpenReportFolder, window, cx);
                }
                "enter" | "escape" | "space" if !event.is_held => {
                    self.close_properties(window, cx)
                }
                "tab" => window.focus(&self.properties_focus, cx),
                _ => {}
            }
            cx.stop_propagation();
            return;
        }
        self.menu_bar.alt_pending = false;
        self.chrome_keyboard = true;
        self.chrome_activity = true;
        if self.entry_key(event, window, cx) {
            return;
        }
        if self.search_key(event, window, cx) {
            return;
        }
        if self.equalizer.is_some() && key != "tab" {
            if key == "escape" {
                self.command(Command::EqClose, window, cx);
            }
            cx.stop_propagation();
            return;
        }
        if self.now_playing
            && self.entry.is_none()
            && key == "f10"
            && !event.is_held
            && !event.keystroke.modifiers.shift
        {
            self.focus_menu_start(window, cx);
            cx.stop_propagation();
            return;
        }
        if self.entry.is_none()
            && self.now_playing
            && event.keystroke.modifiers.alt
            && !event.keystroke.modifiers.control
            && !event.keystroke.modifiers.platform
        {
            let menu = menu_bar::shortcut(key)
                .or_else(|| (key == "r").then_some(Menu::TitleOverflow));
            if let Some(menu) = menu {
                if !event.is_held {
                    self.open_keyboard_heading(menu, window, cx);
                }
                cx.stop_propagation();
                return;
            }
        }
        if self.heading_key(event, window, cx) || self.menu_key(event, window, cx) {
            return;
        }
        if key == "escape" && self.error.take().is_some() {
            cx.stop_propagation();
            cx.notify();
            return;
        }
        if key == "tab" {
            if self.menu.is_some() {
                self.dismiss_menu();
                self.sync_menu_focus(window, cx);
            }
            if event.keystroke.modifiers.shift {
                window.focus_prev(cx);
            } else {
                window.focus_next(cx);
            }
            cx.stop_propagation();
            return;
        }
        let disc_action = if self.disc
            && key == "home"
            && !event.is_held
            && self.navigation.as_ref().is_some_and(Navigation::has_menu)
        {
            Some(DiscAction::Open)
        } else if self.disc && self.disc_keys_enabled() {
            match key {
                "p" if self.is_bluray() && !event.is_held => Some(DiscAction::Popup),
                "up" => Some(DiscAction::Up),
                "down" => Some(DiscAction::Down),
                "left" => Some(DiscAction::Left),
                "right" => Some(DiscAction::Right),
                "enter" if !event.is_held => Some(DiscAction::Activate),
                _ => None,
            }
        } else {
            None
        };
        if let Some(action) = disc_action {
            cx.stop_propagation();
            self.dispatch_command(
                Some(self.state.generation),
                Command::Navigate(NavigationKind::DiscMenu, action as i32),
                window,
                cx,
            );
            return;
        }
        // Single-source-of-truth shortcut resolution via CommandRegistry (A02).
        let ctx = CommandContext::from_view(self, window.is_fullscreen());
        let mods = ShortcutModifiers::from(&event.keystroke.modifiers);
        let Some(command) = CommandRegistry::resolve_shortcut(key, mods, event.is_held, &ctx)
        else {
            return;
        };
        if key == "f11"
            && matches!(command, Command::Fullscreen)
            && let Some(player) = &self.player
        {
            player.trace_f11();
        }
        cx.stop_propagation();
        self.dispatch_command(Some(self.state.generation), command, window, cx);
    }

    // Preserve the Mini window across F11, but use the normal fullscreen
    // viewport, controls and input while it occupies the monitor.
    pub(crate) fn mini_player(&self, fullscreen: bool) -> bool {
        self.compact_restore.is_some() && self.now_playing && !fullscreen
    }

    pub(crate) fn restore_mini(&mut self, window: &mut Window) {
        if !window.is_fullscreen()
            && let Some(restore) = self.compact_restore.take()
        {
            window.resize(restore);
        }
    }

    pub(crate) fn transport_layout(&self, window: &Window) -> TransportLayout {
        let viewport = window.viewport_size();
        let has_video = self.state.extent != 0
            || self
                .current
                .as_ref()
                .and_then(|path| media_extension(path))
                .is_some_and(|video| video);
        TransportLayout::calculate(
            self.now_playing,
            has_video,
            window.is_fullscreen(),
            self.mini_player(window.is_fullscreen()),
            window.is_maximized(),
            f32::from(viewport.width).into(),
            f32::from(viewport.height).into(),
        )
    }

    pub(crate) fn pointer_activity(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.chrome_activity = true;
        self.wake.notify();
        if window.is_fullscreen()
            && self.menu.is_none()
            && self.chrome_keyboard
            && f32::from(window.mouse_position().y) >= TITLE_HEIGHT
            && self
                .menu_bar
                .focus
                .iter()
                .any(|heading| heading.is_focused(window))
        {
            self.chrome_keyboard = false;
            window.focus(&self.focus, cx);
        }
        if self.chrome.opacity < 1.0 || window.is_fullscreen() {
            let layout = self.transport_layout(window);
            if self.update_chrome(window, &layout, cx) {
                cx.notify();
            }
        }
    }

    pub(crate) fn update_chrome(
        &mut self,
        window: &mut Window,
        layout: &TransportLayout,
        cx: &mut Context<Self>,
    ) -> bool {
        let viewport = window.viewport_size();
        let geometry = (viewport, window.is_fullscreen());
        let now = Instant::now();
        if self.chrome_geometry != Some(geometry) {
            self.chrome_geometry = Some(geometry);
            self.chrome_protected_until = self
                .chrome_protected_until
                .max(now + Duration::from_millis(350));
        }
        let pointer = window.mouse_position();
        let y = f32::from(pointer.y);
        let inside = window.is_window_hovered()
            && pointer.x >= px(0.0)
            && pointer.x < viewport.width
            && y >= 0.0
            && pointer.y <= viewport.height;
        let fullscreen_video = self.now_playing && window.is_fullscreen();
        let header_hover = inside && y < TITLE_HEIGHT;
        let heading_focused = self
            .menu_bar
            .focus
            .iter()
            .any(|heading| heading.is_focused(window))
            || self.title_focus.contains_focused(window, cx);
        let heading_open = self
            .menu_anchor()
            .is_some_and(|menu| menu.in_titlebar() || menu == Menu::TitleOverflow);
        let reveal = header_hover
            || heading_open
            || self.menu_bar.alt_pending
            || (self.chrome_keyboard && heading_focused && window.is_window_active());
        let title_changed =
            self.overlay
                .reveal_title(fullscreen_video, reveal, cx.reduce_motion(), now);
        let pointer_over = (header_hover
            && (fullscreen_video || layout.shows(TransportLayout::TITLE)))
            || (inside && y >= f32::from(viewport.height) - layout.footer_height as f32);
        self.overlay.cursor(
            self.hwnd,
            fullscreen_video
                && window.is_window_active()
                && self.menu.is_none()
                && self.properties.is_none()
                && self.entry.is_none()
                && self.open_media.is_none()
                && self.equalizer.is_none()
                && !self.picker_open
                && !self.play_pressed
                && self.volume_grab_offset.is_none()
                && !self.scrub.as_ref().is_some_and(|s| s.held),
            now,
        );
        let keyboard = window.is_window_active()
            && (self.menu_bar.alt_pending
                || (self.chrome_keyboard
                    && (self
                        .menu_bar
                        .focus
                        .iter()
                        .any(|heading| heading.is_focused(window))
                        || self.title_focus.contains_focused(window, cx)
                        || self.transport_focus.contains_focused(window, cx))));
        let protect = now < self.chrome_protected_until
            || self.menu.is_some()
            || self.properties.is_some()
            || self.open_media.is_some()
            || self.entry.is_some()
            || self.equalizer.is_some()
            || self.picker_open
            || self.scrub.as_ref().is_some_and(|scrub| scrub.held)
            || self.play_pressed
            || keyboard
            || self.error.is_some();
        let disc_menu = self.disc
            && self
                .navigation
                .as_ref()
                .is_some_and(Navigation::interactive);
        let eligible = self.now_playing
            && !self.mini_player(window.is_fullscreen())
            && !self.closing
            && (self.state.playing() || (disc_menu && self.state.ready()))
            && self.state.extent != 0;
        let activity = std::mem::take(&mut self.chrome_activity);
        let frame = self
            .player
            .as_ref()
            .map_or_else(ChromeFrame::default, |player| {
                player.chrome(eligible, protect, pointer_over, activity)
            });
        if self.options.trace.is_some() {
            let hidden = frame.opacity == 0.0;
            let inputs = (eligible, protect, pointer_over, keyboard, hidden);
            if self.chrome_trace != Some(inputs) {
                self.chrome_trace = Some(inputs);
                self.options.record(&format!(
                    "chrome eligible {eligible} protected {protect} pointer {pointer_over} keyboard {keyboard} hidden {hidden}"
                ));
            }
        }
        if frame == self.chrome {
            return title_changed;
        }
        if frame.opacity == 0.0
            && self.chrome.opacity > 0.0
            && !protect
            && (self.transport_focus.contains_focused(window, cx)
                || self.title_focus.contains_focused(window, cx)
                || window.focused(cx).is_none())
        {
            window.focus(&self.focus, cx);
        }
        self.chrome = frame;
        true
    }
}

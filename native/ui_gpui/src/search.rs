use std::ops::Range;

use gpui::{
    App, Bounds, ClipboardItem, Context, CursorStyle, ElementId, ElementInputHandler, Entity,
    EntityInputHandler, GlobalElementId, KeyDownEvent, LayoutId, MouseButton, MouseDownEvent,
    Pixels, Point, Role, ShapedLine, Stateful, Style, TextAlign, TextRun, UTF16Selection,
    UnderlineStyle, Window, div, fill, point, prelude::*, px, relative, rgb, size,
};

use crate::{
    Command, MediaApp,
    appearance::Palette,
    controls::{glyph, ui_button},
};

#[path = "search/edit.rs"]
mod edit;

pub type SearchEdit = edit::Editor<(ShapedLine, Bounds<Pixels>, Pixels)>;

impl SearchEdit {
    fn index_at(&self, at: Point<Pixels>) -> Option<usize> {
        let (line, bounds, offset) = self.paint.as_ref()?;
        if line.text.as_ref() != self.text {
            return None;
        }
        Some(self.floor(line.closest_index_for_x(at.x - bounds.left() + *offset)))
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Field {
    Search,
    Dialog,
}

impl Field {
    fn focus(self, view: &MediaApp) -> &gpui::FocusHandle {
        match self {
            Self::Search => &view.search_focus,
            Self::Dialog => &view.entry_focus,
        }
    }

    fn editor(self, view: &MediaApp) -> Option<&SearchEdit> {
        match self {
            Self::Search => Some(&view.search_edit),
            Self::Dialog => view.entry.as_ref().map(|entry| &entry.edit),
        }
    }

    fn editor_mut(self, view: &mut MediaApp) -> Option<&mut SearchEdit> {
        match self {
            Self::Search => Some(&mut view.search_edit),
            Self::Dialog => view.entry.as_mut().map(|entry| &mut entry.edit),
        }
    }
}

impl MediaApp {
    pub(crate) fn clear_search(&mut self) {
        self.search_edit = SearchEdit::default();
        self.library_query.clear();
        self.browser.invalidate_gallery();
    }

    fn input_field(&self) -> Field {
        if self.entry.is_some() { Field::Dialog } else { Field::Search }
    }

    fn active_editor(&self) -> &SearchEdit {
        self.entry.as_ref().map_or(&self.search_edit, |entry| &entry.edit)
    }

    fn active_editor_mut(&mut self) -> &mut SearchEdit {
        self.entry.as_mut().map_or(&mut self.search_edit, |entry| &mut entry.edit)
    }

    fn update_input(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if let Some(entry) = self.entry.as_mut() {
            entry.error = false;
            window.notify_text_input_changed(&self.entry_focus);
            cx.notify();
            return;
        }
        let query = self.search_edit.text.trim().to_lowercase();
        if query != self.library_query {
            if self
                .browser
                .selected_playlist
                .as_ref()
                .is_some_and(|s| !crate::library::playlist_matches(&s.path, &query))
            {
                self.browser.selected_playlist = None;
                if matches!(self.menu_anchor(), Some(crate::Menu::Playlist(_))) {
                    self.dismiss_menu();
                    self.sync_menu_focus(window, cx);
                }
            }
            self.browser.invalidate_gallery();
            self.library_query = query;
            self.browser.selected.clear();
        }
        window.notify_text_input_changed(&self.search_focus);
        cx.notify();
    }

    pub(crate) fn entry_key(
        &mut self,
        event: &KeyDownEvent,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> bool {
        if self.entry.is_none() || event.keystroke.key == "tab" {
            return false;
        }
        let key = event.keystroke.key.as_str();
        if self.active_editor().composing() {
            return self.composition_key(key, window, cx);
        }
        match key {
            "enter" if !event.is_held && self.open_media.is_some() =>
                self.media_action(crate::open_media::Action::Submit, window, cx),
            "enter" if !event.is_held => self.submit_entry(window, cx),
            "escape" if self.open_media.is_some() =>
                self.media_action(crate::open_media::Action::Cancel, window, cx),
            "escape" => self.close_entry(window, cx),
            _ => return self.edit_key(event, window, cx),
        }
        cx.stop_propagation();
        cx.notify();
        true
    }

    pub(crate) fn search_key(
        &mut self,
        event: &KeyDownEvent,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> bool {
        let key = event.keystroke.key.as_str();
        if self.now_playing || !self.search_focus.is_focused(window) || matches!(key, "tab" | "f11") {
            return false;
        }
        if self.search_edit.composing() {
            return self.composition_key(key, window, cx);
        }
        match key {
            "escape" if !self.search_edit.text.is_empty() => {
                self.clear_search();
                self.browser.selected.clear();
            }
            "escape" | "enter" => {
                self.sidebar_open = false;
                window.focus(&self.focus, cx);
            }
            _ => return self.edit_key(event, window, cx),
        }
        self.update_input(window, cx);
        cx.stop_propagation();
        true
    }

    fn composition_key(&mut self, key: &str, window: &mut Window, cx: &mut Context<Self>) -> bool {
        if key == "escape" {
            self.active_editor_mut().cancel_composition();
            self.update_input(window, cx);
            cx.stop_propagation();
        }
        // Keep the app's commands out of the IME's composition session.
        true
    }

    fn edit_key(&mut self, event: &KeyDownEvent, window: &mut Window, cx: &mut Context<Self>) -> bool {
        let key = event.keystroke.key.as_str();
        let modifiers = event.keystroke.modifiers;
        let edit = self.active_editor_mut();
        match (modifiers.control, key) {
            (true, "a" | "f") => {
                edit.anchor = 0;
                edit.cursor = edit.text.len();
            }
            (true, "c" | "x") if !edit.selection().is_empty() => {
                // Cut must copy exactly the same clusters that Delete removes.
                let range = if key == "x" { edit.selected_clusters() } else { edit.selection() };
                cx.write_to_clipboard(ClipboardItem::new_string(edit.text[range].into()));
                if key == "x" {
                    edit.delete(false);
                }
            }
            (true, "v") => {
                if let Some(value) = cx.read_from_clipboard().and_then(|entry| entry.text()) {
                    edit.commit(None, &value);
                }
            }
            (_, "backspace" | "delete") => edit.delete(key == "backspace"),
            (_, "left" | "right" | "home" | "end") => edit.navigate(key, modifiers.shift),
            // GPUI sends ordinary text and IME changes through the platform
            // handler after this keydown. Do not insert key_char a second time.
            _ => return true,
        }
        self.update_input(window, cx);
        cx.stop_propagation();
        true
    }
}

impl EntityInputHandler for MediaApp {
    fn text_for_range(
        &mut self,
        range: Range<usize>,
        actual: &mut Option<Range<usize>>,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<String> {
        let range = self.active_editor().bytes(range);
        *actual = Some(self.active_editor().utf16(range.clone()));
        Some(self.active_editor().text[range].to_owned())
    }

    fn selected_text_range(
        &mut self,
        _: bool,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<UTF16Selection> {
        Some(UTF16Selection {
            range: self.active_editor().utf16(self.active_editor().selection()),
            reversed: self.active_editor().cursor < self.active_editor().anchor,
        })
    }

    fn set_selected_text_range(
        &mut self,
        range: Range<usize>,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let range = self.active_editor().bytes(range);
        self.active_editor_mut().anchor = range.start;
        self.active_editor_mut().cursor = range.end;
        window.notify_text_selection_changed(self.input_field().focus(self));
        cx.notify();
    }

    fn text_length_utf16(&mut self, _: &mut Window, _: &mut Context<Self>) -> Option<usize> {
        Some(self.active_editor().text.encode_utf16().count())
    }

    fn marked_text_range(&self, _: &mut Window, _: &mut Context<Self>) -> Option<Range<usize>> {
        self.active_editor()
            .marked
            .clone()
            .map(|range| self.active_editor().utf16(range))
    }

    fn unmark_text(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.active_editor_mut().unmark();
        self.update_input(window, cx);
    }

    fn replace_text_in_range(
        &mut self,
        range: Option<Range<usize>>,
        value: &str,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if !self.input_field().focus(self).is_focused(window) {
            return;
        }
        self.active_editor_mut().commit(range, value);
        self.update_input(window, cx);
    }

    fn replace_and_mark_text_in_range(
        &mut self,
        range: Option<Range<usize>>,
        value: &str,
        pick: Option<Range<usize>>,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if !self.input_field().focus(self).is_focused(window) {
            return;
        }
        self.active_editor_mut().compose(range, value, pick);
        self.update_input(window, cx);
    }

    fn bounds_for_range(
        &mut self,
        range: Range<usize>,
        _: Bounds<Pixels>,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<Bounds<Pixels>> {
        let edit = self.active_editor();
        let (line, bounds, offset) = edit.paint.as_ref()?;
        if line.text.as_ref() != edit.text {
            return None;
        }
        let range = edit.bytes(range);
        let x = |index| bounds.left() + line.x_for_index(index) - *offset;
        Some(Bounds::from_corners(
            point(x(range.start).min(x(range.end)), bounds.top()),
            point(x(range.end).max(x(range.start)), bounds.bottom()),
        ))
    }

    fn character_index_for_point(
        &mut self,
        point: Point<Pixels>,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<usize> {
        let index = self.active_editor().index_at(point)?;
        Some(self.active_editor().text[..index].encode_utf16().count())
    }
}

struct SearchText {
    field: Field,
    view: Entity<MediaApp>,
    palette: Palette,
}

impl Element for SearchText {
    type RequestLayoutState = ();
    type PrepaintState = Option<(ShapedLine, Pixels)>;

    fn id(&self) -> Option<ElementId> {
        None
    }
    fn source_location(&self) -> Option<&'static std::panic::Location<'static>> {
        None
    }

    fn request_layout(
        &mut self,
        _: Option<&GlobalElementId>,
        _: Option<&gpui::InspectorElementId>,
        window: &mut Window,
        cx: &mut App,
    ) -> (LayoutId, ()) {
        let mut style = Style::default();
        style.size.width = relative(1.0).into();
        style.size.height = window.line_height().into();
        (window.request_layout(style, [], cx), ())
    }

    fn prepaint(
        &mut self,
        _: Option<&GlobalElementId>,
        _: Option<&gpui::InspectorElementId>,
        bounds: Bounds<Pixels>,
        _: &mut (),
        window: &mut Window,
        cx: &mut App,
    ) -> Self::PrepaintState {
        let edit = self.field.editor(self.view.read(cx))?;
        let style = window.text_style();
        let empty = edit.text.is_empty() && self.field == Field::Search;
        let display = if empty {
            "Search".into()
        } else {
            edit.text.clone().into()
        };
        let run = TextRun {
            len: if empty {
                "Search".len()
            } else {
                edit.text.len()
            },
            font: style.font(),
            color: rgb(if empty {
                self.palette.muted
            } else {
                self.palette.text
            })
            .into(),
            background_color: None,
            underline: None,
            strikethrough: None,
        };
        let runs = if let Some(marked) = &edit.marked {
            vec![
                TextRun {
                    len: marked.start,
                    ..run.clone()
                },
                TextRun {
                    len: marked.len(),
                    underline: Some(UnderlineStyle {
                        color: Some(run.color),
                        thickness: px(1.0),
                        wavy: false,
                    }),
                    ..run.clone()
                },
                TextRun {
                    len: run.len - marked.end,
                    ..run
                },
            ]
        } else {
            vec![run]
        };
        let line = window.text_system().shape_line(
            display,
            style.font_size.to_pixels(window.rem_size()),
            &runs,
            None,
        );
        let scroll = (line.x_for_index(edit.cursor) - (bounds.size.width - px(2.0))).max(px(0.0));
        Some((line, scroll))
    }

    fn paint(
        &mut self,
        _: Option<&GlobalElementId>,
        _: Option<&gpui::InspectorElementId>,
        bounds: Bounds<Pixels>,
        _: &mut (),
        state: &mut Self::PrepaintState,
        window: &mut Window,
        cx: &mut App,
    ) {
        let Some((line, scroll)) = state.take() else {
            return;
        };
        let view = self.view.read(cx);
        let Some(edit) = self.field.editor(view) else { return };
        let focus = self.field.focus(view).clone();
        let selection = edit.selection();
        let cursor = edit.cursor;
        let origin = point(bounds.left() - scroll, bounds.top());
        window.handle_input(
            &focus,
            ElementInputHandler::new(bounds, self.view.clone()),
            cx,
        );
        if focus.is_focused(window) && !selection.is_empty() {
            let start = origin.x + line.x_for_index(selection.start);
            let end = origin.x + line.x_for_index(selection.end);
            window.paint_quad(fill(
                Bounds::from_corners(
                    point(start.min(end), bounds.top()),
                    point(start.max(end), bounds.bottom()),
                ),
                rgb(self.palette.accent).opacity(0.30),
            ));
        }
        let _ = line.paint(
            origin,
            window.line_height(),
            TextAlign::Left,
            None,
            window,
            cx,
        );
        if focus.is_focused(window) && selection.is_empty() {
            window.paint_quad(fill(
                Bounds::new(
                    point(origin.x + line.x_for_index(cursor), bounds.top()),
                    size(px(1.0), bounds.size.height),
                ),
                rgb(self.palette.text),
            ));
        }
        self.view.update(cx, |view, _| {
            if let Some(edit) = self.field.editor_mut(view) {
                edit.paint = Some((line, bounds, scroll));
            }
        });
    }
}

fn input_field(
    view: &MediaApp,
    field: Field,
    id: &'static str,
    label: &'static str,
    cx: &Context<MediaApp>,
) -> Stateful<gpui::Div> {
    div()
        .id(id)
        .role(Role::TextInput)
        .aria_label(label)
        .aria_value(field.editor(view).map(|edit| edit.text.clone()).unwrap_or_default())
        .track_focus(field.focus(view))
        .tab_stop(true)
        .cursor(CursorStyle::IBeam)
        .min_w(px(0.0))
        .overflow_hidden()
        .on_mouse_down(
            MouseButton::Left,
            cx.listener(move |view, press: &MouseDownEvent, window, cx| {
                let Some(edit) = field.editor_mut(view) else { return };
                let index = edit.index_at(press.position).unwrap_or(edit.text.len());
                edit.cursor = index;
                if !press.modifiers.shift {
                    edit.anchor = index;
                }
                let focus = field.focus(view);
                window.focus(focus, cx);
                window.request_virtual_keyboard();
                window.notify_text_selection_changed(focus);
                cx.notify();
            }),
        )
        .child(SearchText {
            view: cx.entity(),
            palette: view.palette(),
            field,
        })
}

pub(crate) fn entry_field(
    view: &MediaApp,
    label: &'static str,
    cx: &Context<MediaApp>,
) -> Stateful<gpui::Div> {
    let palette = view.palette();
    input_field(view, Field::Dialog, "entry-field", label, cx)
        .w_full()
        .h(px(34.0))
        .px(px(8.0))
        .rounded(px(4.0))
        .border_b_1()
        .border_color(rgb(palette.accent))
        .bg(gpui::rgba(palette.surface))
        .flex()
        .items_center()
}

pub fn field(view: &MediaApp, window: &Window, cx: &Context<MediaApp>) -> Stateful<gpui::Div> {
    let palette = view.palette();
    let focused = view.search_focus.is_focused(window);
    div()
        .id("library-inline-search")
        .h(px(32.0))
        .mx(px(12.0))
        .px(px(8.0))
        .flex()
        .items_center()
        .gap(px(6.0))
        .rounded(px(4.0))
        .border_b_1()
        .border_color(if focused {
            gpui::rgb(palette.accent)
        } else {
            gpui::rgba(palette.border)
        })
        .when(focused, |field| field.border_b_2())
        .bg(palette.navigation_fill())
        .child(input_field(view, Field::Search, "library-search-text", "Search this page", cx).flex_1())
        .when(view.search_edit.text.is_empty(), |field| {
            field.child(glyph("\u{e721}", 12.0))
        })
        .when(!view.search_edit.text.is_empty(), |field| {
            field.child(
                ui_button(
                    "library-search-clear",
                    "Clear search",
                    Command::ClearSearch,
                    true,
                    cx,
                )
                .size(px(24.0))
                .child(crate::controls::system_glyph("\u{e8bb}", 10.0)),
            )
        })
}

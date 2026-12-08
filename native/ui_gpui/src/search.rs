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

#[derive(Default)]
pub struct SearchEdit {
    pub text: String,
    anchor: usize,
    cursor: usize,
    marked: Option<Range<usize>>,
    paint: Option<(ShapedLine, Bounds<Pixels>, Pixels)>,
}

impl SearchEdit {
    fn selection(&self) -> Range<usize> {
        self.anchor.min(self.cursor)..self.anchor.max(self.cursor)
    }

    fn offset(&self, utf16: usize) -> usize {
        let mut units = 0;
        for (index, character) in self.text.char_indices() {
            if units + character.len_utf16() > utf16 {
                return index;
            }
            units += character.len_utf16();
        }
        self.text.len()
    }

    fn utf16(&self, range: Range<usize>) -> Range<usize> {
        self.text[..range.start].encode_utf16().count()
            ..self.text[..range.end].encode_utf16().count()
    }

    fn bytes(&self, range: Range<usize>) -> Range<usize> {
        let start = self.offset(range.start);
        start..self.offset(range.end).max(start)
    }

    fn replace(&mut self, range: Range<usize>, value: &str) -> Range<usize> {
        let room = 8192 - (self.text.len() - range.len());
        let mut text = String::new();
        for character in value.chars().filter(|character| !character.is_control()) {
            if text.len() + character.len_utf8() > room {
                break;
            }
            text.push(character);
        }
        let inserted = range.start..range.start + text.len();
        self.text.replace_range(range, &text);
        self.cursor = inserted.end;
        self.anchor = self.cursor;
        inserted
    }

    fn left(&self) -> usize {
        self.text[..self.cursor]
            .char_indices()
            .next_back()
            .map_or(0, |(index, _)| index)
    }

    fn right(&self) -> usize {
        self.cursor
            + self.text[self.cursor..]
                .chars()
                .next()
                .map_or(0, char::len_utf8)
    }

    fn index_at(&self, at: Point<Pixels>) -> Option<usize> {
        let (line, bounds, offset) = self.paint.as_ref()?;
        if line.text.as_ref() != self.text {
            return None;
        }
        Some(line.closest_index_for_x(at.x - bounds.left() + *offset))
    }
}

impl MediaApp {
    pub(crate) fn clear_search(&mut self) {
        self.search_edit = SearchEdit::default();
        self.library_query.clear();
    }

    fn update_search(&mut self, window: &mut Window, cx: &mut Context<Self>) {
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
            self.library_query = query;
            self.browser.selected.clear();
        }
        window.notify_text_input_changed(&self.search_focus);
        cx.notify();
    }

    pub(crate) fn search_key(
        &mut self,
        event: &KeyDownEvent,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> bool {
        if self.now_playing || !self.search_focus.is_focused(window) {
            return false;
        }
        let key = event.keystroke.key.as_str();
        if matches!(key, "tab" | "f11") {
            return false;
        }
        let modifiers = event.keystroke.modifiers;
        let edit = &mut self.search_edit;
        let range = edit.selection();
        match (modifiers.control, key) {
            (_, "escape") if !edit.text.is_empty() => self.clear_search(),
            (_, "escape" | "enter") => {
                self.sidebar_open = false;
                window.focus(&self.focus, cx);
            }
            (true, "a" | "f") => {
                edit.anchor = 0;
                edit.cursor = edit.text.len();
            }
            (true, "c" | "x") if !range.is_empty() => {
                cx.write_to_clipboard(ClipboardItem::new_string(edit.text[range.clone()].into()));
                if key == "x" {
                    edit.replace(range, "");
                    edit.marked = None;
                }
            }
            (true, "v") => {
                if let Some(value) = cx.read_from_clipboard().and_then(|entry| entry.text()) {
                    edit.replace(range, &value);
                    edit.marked = None;
                }
            }
            (_, "backspace" | "delete") => {
                let range = if !range.is_empty() {
                    range
                } else if key == "backspace" {
                    edit.left()..edit.cursor
                } else {
                    edit.cursor..edit.right()
                };
                edit.replace(range, "");
                edit.marked = None;
            }
            (_, "left" | "right" | "home" | "end") => {
                edit.cursor = match key {
                    "left" if !range.is_empty() && !modifiers.shift => range.start,
                    "right" if !range.is_empty() && !modifiers.shift => range.end,
                    "left" => edit.left(),
                    "right" => edit.right(),
                    "home" => 0,
                    _ => edit.text.len(),
                };
                if !modifiers.shift {
                    edit.anchor = edit.cursor;
                }
            }
            // GPUI dispatches ordinary text and IME changes through the
            // platform handler. Keep them out of the playback shortcuts.
            _ => return true,
        }
        self.update_search(window, cx);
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
        let range = self.search_edit.bytes(range);
        *actual = Some(self.search_edit.utf16(range.clone()));
        Some(self.search_edit.text[range].to_owned())
    }

    fn selected_text_range(
        &mut self,
        _: bool,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<UTF16Selection> {
        Some(UTF16Selection {
            range: self.search_edit.utf16(self.search_edit.selection()),
            reversed: self.search_edit.cursor < self.search_edit.anchor,
        })
    }

    fn set_selected_text_range(
        &mut self,
        range: Range<usize>,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let range = self.search_edit.bytes(range);
        self.search_edit.anchor = range.start;
        self.search_edit.cursor = range.end;
        window.notify_text_selection_changed(&self.search_focus);
        cx.notify();
    }

    fn text_length_utf16(&mut self, _: &mut Window, _: &mut Context<Self>) -> Option<usize> {
        Some(self.search_edit.text.encode_utf16().count())
    }

    fn marked_text_range(&self, _: &mut Window, _: &mut Context<Self>) -> Option<Range<usize>> {
        self.search_edit
            .marked
            .clone()
            .map(|range| self.search_edit.utf16(range))
    }

    fn unmark_text(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.search_edit.marked = None;
        self.update_search(window, cx);
    }

    fn replace_text_in_range(
        &mut self,
        range: Option<Range<usize>>,
        value: &str,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let edit = &mut self.search_edit;
        let range = range
            .map(|range| edit.bytes(range))
            .or_else(|| edit.marked.take())
            .unwrap_or_else(|| edit.selection());
        edit.replace(range, value);
        edit.marked = None;
        self.update_search(window, cx);
    }

    fn replace_and_mark_text_in_range(
        &mut self,
        range: Option<Range<usize>>,
        value: &str,
        pick: Option<Range<usize>>,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let edit = &mut self.search_edit;
        let range = range
            .map(|range| edit.bytes(range))
            .or_else(|| edit.marked.take())
            .unwrap_or_else(|| edit.selection());
        let inserted = edit.replace(range, value);
        if let Some(pick) = pick {
            let utf16 = edit.utf16(inserted.clone());
            let selected = edit.bytes(
                (utf16.start + pick.start).min(utf16.end)..(utf16.start + pick.end).min(utf16.end),
            );
            edit.anchor = selected.start;
            edit.cursor = selected.end;
        }
        edit.marked = (!inserted.is_empty()).then_some(inserted);
        self.update_search(window, cx);
    }

    fn bounds_for_range(
        &mut self,
        range: Range<usize>,
        _: Bounds<Pixels>,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<Bounds<Pixels>> {
        let edit = &self.search_edit;
        let (line, bounds, offset) = edit.paint.as_ref()?;
        if line.text.as_ref() != edit.text {
            return None;
        }
        let range = edit.bytes(range);
        let x = |index| bounds.left() + line.x_for_index(index) - *offset;
        Some(Bounds::from_corners(
            point(x(range.start), bounds.top()),
            point(x(range.end), bounds.bottom()),
        ))
    }

    fn character_index_for_point(
        &mut self,
        point: Point<Pixels>,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<usize> {
        let index = self.search_edit.index_at(point)?;
        Some(self.search_edit.text[..index].encode_utf16().count())
    }
}

struct SearchText {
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
        let edit = &self.view.read(cx).search_edit;
        let style = window.text_style();
        let empty = edit.text.is_empty();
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
        let focus = view.search_focus.clone();
        let selection = view.search_edit.selection();
        let cursor = view.search_edit.cursor;
        let origin = point(bounds.left() - scroll, bounds.top());
        window.handle_input(
            &focus,
            ElementInputHandler::new(bounds, self.view.clone()),
            cx,
        );
        if focus.is_focused(window) && !selection.is_empty() {
            window.paint_quad(fill(
                Bounds::from_corners(
                    point(origin.x + line.x_for_index(selection.start), bounds.top()),
                    point(origin.x + line.x_for_index(selection.end), bounds.bottom()),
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
            view.search_edit.paint = Some((line, bounds, scroll))
        });
    }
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
        .child(
            div()
                .id("library-search-text")
                .role(Role::TextInput)
                .aria_label("Search this page")
                .aria_value(view.search_edit.text.clone())
                .track_focus(&view.search_focus)
                .tab_stop(true)
                .cursor(CursorStyle::IBeam)
                .flex_1()
                .min_w(px(0.0))
                .overflow_hidden()
                .on_mouse_down(
                    MouseButton::Left,
                    cx.listener(|view, press: &MouseDownEvent, window, cx| {
                        let edit = &mut view.search_edit;
                        let index = edit.index_at(press.position).unwrap_or(edit.text.len());
                        edit.cursor = index;
                        if !press.modifiers.shift {
                            edit.anchor = index;
                        }
                        window.focus(&view.search_focus, cx);
                        window.request_virtual_keyboard();
                        window.notify_text_selection_changed(&view.search_focus);
                        cx.notify();
                    }),
                )
                .child(SearchText {
                    view: cx.entity(),
                    palette,
                }),
        )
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

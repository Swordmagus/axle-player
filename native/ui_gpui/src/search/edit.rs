//! The platform addresses UTF-16 code units, storage and shaping use UTF-8
//! byte offsets, and keyboard navigation operates on grapheme clusters.
use std::ops::Range;
use unicode_segmentation::UnicodeSegmentation;

const BYTE_LIMIT: usize = 8192;

pub struct Editor<P> {
    pub text: String,
    pub(super) anchor: usize,
    pub(super) cursor: usize,
    pub(super) marked: Option<Range<usize>>,
    // Composition can replace an existing selection. Cancellation restores it.
    before_mark: Option<(String, usize, usize)>,
    pub(super) paint: Option<P>,
}

impl<P> Default for Editor<P> {
    fn default() -> Self {
        Self {
            text: String::new(),
            anchor: 0,
            cursor: 0,
            marked: None,
            before_mark: None,
            paint: None,
        }
    }
}

impl<P> Editor<P> {
    pub fn selected(text: String) -> Self {
        let mut editor = Self::default();
        editor.replace(0..0, &text);
        editor.anchor = 0;
        editor
    }

    pub(super) fn selection(&self) -> Range<usize> {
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

    pub(super) fn utf16(&self, range: Range<usize>) -> Range<usize> {
        self.text[..range.start].encode_utf16().count()
            ..self.text[..range.end].encode_utf16().count()
    }

    pub(super) fn bytes(&self, range: Range<usize>) -> Range<usize> {
        let start = self.offset(range.start);
        start..self.offset(range.end).max(start)
    }

    fn replace(&mut self, range: Range<usize>, value: &str) -> Range<usize> {
        let room = BYTE_LIMIT - (self.text.len() - range.len());
        let mut text = String::new();
        for cluster in value.graphemes(true) {
            if cluster.chars().any(char::is_control) {
                continue;
            }
            if cluster.len() > room - text.len() {
                break;
            }
            text.push_str(cluster);
        }
        let inserted = range.start..range.start + text.len();
        self.text.replace_range(range, &text);
        self.cursor = inserted.end;
        self.anchor = self.cursor;
        inserted
    }

    // An explicit platform range supersedes the old mark, even when it
    // targets another part of the buffer. Both handlers consume that mark.
    fn replace_active(&mut self, range: Option<Range<usize>>, value: &str) -> Range<usize> {
        let previous = self.marked.take();
        let bytes = range.map(|range| self.bytes(range))
            .or(previous)
            .unwrap_or_else(|| self.selection());
        self.replace(bytes, value)
    }

    pub(super) fn commit(&mut self, range: Option<Range<usize>>, value: &str) {
        if value.is_empty() && range.is_none() && self.cancel_composition() {
            return;
        }
        self.replace_active(range, value);
        self.unmark();
    }

    pub(super) fn compose(
        &mut self,
        range: Option<Range<usize>>,
        value: &str,
        pick: Option<Range<usize>>,
    ) {
        if value.is_empty() && range.is_none() && self.cancel_composition() {
            return;
        }
        if self.marked.is_none() || range.is_some() {
            self.before_mark = Some((self.text.clone(), self.anchor, self.cursor));
        }
        let inserted = self.replace_active(range, value);
        if let Some(pick) = pick {
            let units = self.utf16(inserted.clone());
            let start = units.start.saturating_add(pick.start).min(units.end);
            let end = units.start.saturating_add(pick.end).min(units.end);
            let selected = self.bytes(start..end);
            self.anchor = selected.start;
            self.cursor = selected.end;
        }
        if inserted.is_empty() {
            self.unmark();
        } else {
            self.marked = Some(inserted);
        }
    }

    pub(super) fn unmark(&mut self) {
        self.marked = None;
        self.before_mark = None;
    }

    pub(super) fn cancel_composition(&mut self) -> bool {
        if let Some((text, anchor, cursor)) = self.before_mark.take() {
            self.text = text;
            self.anchor = anchor;
            self.cursor = cursor;
            self.marked = None;
            return true;
        }
        false
    }

    pub(super) fn floor(&self, offset: usize) -> usize {
        self.text.grapheme_indices(true).map(|(i, _)| i)
            .chain(std::iter::once(self.text.len()))
            .take_while(|&i| i <= offset).last().unwrap_or(0)
    }

    fn ceil(&self, offset: usize) -> usize {
        self.text.grapheme_indices(true).map(|(i, _)| i)
            .find(|&i| i >= offset).unwrap_or(self.text.len())
    }

    pub(super) fn navigate(&mut self, key: &str, extend: bool) {
        let range = self.selection();
        self.cursor = match key {
            "left" if !extend && !range.is_empty() => self.floor(range.start),
            "right" if !extend && !range.is_empty() => self.ceil(range.end),
            "left" => self.floor(self.cursor.saturating_sub(1)),
            "right" => self.ceil(self.cursor + 1),
            "home" => 0,
            _ => self.text.len(),
        };
        if !extend {
            self.anchor = self.cursor;
        }
    }

    pub(super) fn delete(&mut self, backspace: bool) {
        let range = self.selection();
        let at = self.cursor;
        let bytes = if !range.is_empty() {
            self.floor(range.start)..self.ceil(range.end)
        } else if backspace {
            self.floor(at.saturating_sub(1))..self.ceil(at)
        } else {
            self.floor(at)..self.ceil(at + 1)
        };
        self.replace(bytes, "");
        self.unmark();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    type Edit = Editor<()>;

    #[test]
    fn move_delete_and_backspace_keep_whole_clusters() {
        for letter in ["é", "e\u{301}", "👨‍👩‍👧‍👦", "🇦🇺", "𐐷", "בּ"] {
            let mut edit = Edit::selected(format!("a{letter}א"));
            edit.navigate("home", false);
            edit.navigate("right", false);
            edit.navigate("right", false);
            assert_eq!(edit.cursor, 1 + letter.len());
            edit.navigate("left", false);
            assert_eq!(edit.cursor, 1);
            edit.delete(false);
            assert_eq!(edit.text, "aא");
            edit.commit(None, letter);
            edit.delete(true);
            assert_eq!(edit.text, "aא");
        }
    }

    #[test]
    fn platform_offsets_round_trip_and_surrogates_never_split() {
        let edit = Edit::selected("a𐐷éבּ👨‍👩‍👧‍👦".into());
        for (start, _) in edit.text.char_indices() {
            let range = start..edit.text.len();
            assert_eq!(edit.bytes(edit.utf16(range.clone())), range);
        }
        assert_eq!(edit.bytes(2..3), 1..5);
        // Windows can report an invalid, backward UTF-16 selection. These
        // are offsets from a platform callback, never an iteration range.
        for (start, end) in [(999, 1), (usize::MAX, 0)] {
            assert_eq!(edit.bytes(start..end), edit.text.len()..edit.text.len());
        }
    }

    #[test]
    fn replacements_share_precedence_filtering_and_truncation() {
        for mode in ["explicit", "marked", "selection"] {
            let mut plain = Edit::selected("abc".into());
            let mut marked = Edit::selected("abc".into());
            for edit in [&mut plain, &mut marked] {
                edit.anchor = 1;
                edit.cursor = 2;
                if mode != "selection" {
                    edit.compose(None, "x", None);
                }
            }
            let range = (mode == "explicit").then_some(0..1);
            plain.commit(range.clone(), "\r𐐷\n");
            marked.compose(range, "\r𐐷\n", Some(0..usize::MAX));
            assert_eq!(plain.text, if mode == "explicit" { "𐐷xc" } else { "a𐐷c" });
            assert_eq!(plain.text, marked.text);
            assert_eq!(plain.marked, None);
            assert_eq!(&marked.text[marked.marked.clone().unwrap()], "𐐷");
            assert_eq!(marked.marked, Some(marked.selection()));
        }
        let mut edit = Edit::selected("x".repeat(BYTE_LIMIT - 5));
        edit.navigate("end", false);
        edit.commit(None, "𐐷e\u{301}");
        assert_eq!(edit.text.len(), BYTE_LIMIT - 1);
        assert!(edit.text.ends_with("𐐷"));
    }

    #[test]
    fn ime_cancel_restores_replaced_selection_and_commit_replaces_mark_once() {
        let mut edit = Edit::selected("old".into());
        edit.compose(None, "ニ", None);
        edit.compose(None, "日本", Some(1..1));
        assert_eq!(edit.cursor, "日".len());
        edit.commit(None, "");
        assert_eq!(edit.text, "old");
        assert_eq!(edit.selection(), 0..3);
        edit.compose(None, "k", None);
        edit.commit(None, "漢");
        assert_eq!(edit.text, "漢");
        assert!(!edit.cancel_composition());
    }
}


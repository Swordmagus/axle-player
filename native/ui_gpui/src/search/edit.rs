//! The platform addresses UTF-16 code units, storage and shaping use UTF-8
//! byte offsets, and keyboard navigation operates on grapheme clusters.
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use std::ops::Range;
use unicode_segmentation::UnicodeSegmentation;

const BYTE_LIMIT: usize = 8192;

enum Composition {
    Idle,
    // The IME still owns Escape and Enter when its first cluster cannot fit.
    // No text or selection has changed, so there is nothing to underline.
    Pending,
    Editing { original: String, anchor: usize, cursor: usize },
}

pub struct Editor<P> {
    pub text: String,
    pub(super) anchor: usize,
    pub(super) cursor: usize,
    pub(super) marked: Option<Range<usize>>,
    composition: Composition,
    pub(super) paint: Option<P>,
}

impl<P> Default for Editor<P> {
    fn default() -> Self {
        Self {
            text: String::new(),
            anchor: 0,
            cursor: 0,
            marked: None,
            composition: Composition::Idle,
            paint: None,
        }
    }
}

impl<P> Editor<P> {
    pub fn selected(text: String) -> Self {
        let mut editor = Self::default();
        editor.commit(None, &text);
        editor.anchor = 0;
        editor
    }

    pub(super) fn selection(&self) -> Range<usize> {
        self.anchor.min(self.cursor)..self.anchor.max(self.cursor)
    }

    pub(super) fn composing(&self) -> bool {
        !matches!(self.composition, Composition::Idle)
    }

    // The platform may select a scalar inside a grapheme. Preserve that
    // logical selection for queries, but edit whole user-visible characters.
    pub(super) fn selected_clusters(&self) -> Range<usize> {
        let range = self.selection();
        let start = self.floor(range.start);
        start..if range.is_empty() { start } else { self.ceil(range.end) }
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

    // Filter and budget before touching text, the current mark or selection.
    // Reject a nonempty input when even its first usable cluster cannot fit.
    fn prepare(&self, range: Option<Range<usize>>, value: &str) -> Option<(Range<usize>, String)> {
        // Explicit UTF-16 ranges and the IME's existing mark take precedence
        // over the current selection. A mark can itself be a combining suffix.
        let range = range.map(|range| self.bytes(range))
            .or_else(|| self.marked.clone())
            .unwrap_or_else(|| self.selected_clusters());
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
        (value.is_empty() || !text.is_empty()).then_some((range, text))
    }

    fn replace(&mut self, range: Range<usize>, text: &str) -> Range<usize> {
        let inserted = range.start..range.start + text.len();
        self.text.replace_range(range, text);
        self.cursor = inserted.end;
        self.anchor = self.cursor;
        inserted
    }

    pub(super) fn commit(&mut self, range: Option<Range<usize>>, value: &str) {
        // Windows can report an empty result after Escape already restored
        // the selection. Only an explicit empty replacement means deletion.
        if value.is_empty() && range.is_none() {
            self.cancel_composition();
            return;
        }
        let Some((range, text)) = self.prepare(range, value) else {
            // A rejected final result ends the session without committing
            // provisional text or losing the original selection.
            self.cancel_composition();
            return;
        };
        self.replace(range, &text);
        self.unmark();
    }

    pub(super) fn compose(
        &mut self,
        range: Option<Range<usize>>,
        value: &str,
        pick: Option<Range<usize>>,
    ) {
        if value.is_empty() {
            self.cancel_composition();
            return;
        }
        let Some((range, text)) = self.prepare(range, value) else {
            // An oversized intermediate update leaves the last valid mark
            // intact for the next update, commit or cancellation.
            if !self.composing() {
                self.composition = Composition::Pending;
            }
            return;
        };
        // Explicit updates can replace all or part of an existing mark.
        // Preserve the state from before the first preedit until it ends.
        if self.marked.is_none() {
            self.composition = Composition::Editing {
                original: self.text.clone(),
                anchor: self.anchor,
                cursor: self.cursor,
            };
        }
        let inserted = self.replace(range, &text);
        if let Some(pick) = pick {
            let units = self.utf16(inserted.clone());
            let start = units.start.saturating_add(pick.start).min(units.end);
            let end = units.start.saturating_add(pick.end).min(units.end);
            let selected = self.bytes(start..end);
            self.anchor = selected.start;
            self.cursor = selected.end;
        }
        self.marked = Some(inserted);
    }

    pub(super) fn unmark(&mut self) {
        self.marked = None;
        self.composition = Composition::Idle;
    }

    // Return whether a replacement was restored. Pending input leaves the
    // original buffer and selection untouched.
    pub(super) fn cancel_composition(&mut self) -> bool {
        let previous = std::mem::replace(&mut self.composition, Composition::Idle);
        self.marked = None;
        if let Composition::Editing { original, anchor, cursor } = previous {
            self.text = original;
            self.anchor = anchor;
            self.cursor = cursor;
            return true;
        }
        false
    }

    pub(super) fn floor(&self, offset: usize) -> usize {
        if offset == 0 || offset >= self.text.len() {
            return offset.min(self.text.len());
        }
        self.text.grapheme_indices(true).map(|(i, _)| i)
            .chain(std::iter::once(self.text.len()))
            .take_while(|&i| i <= offset).last().unwrap_or(0)
    }

    fn ceil(&self, offset: usize) -> usize {
        if offset == 0 || offset >= self.text.len() {
            return offset.min(self.text.len());
        }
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
            self.selected_clusters()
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

    #[test]
    fn rejected_paste_or_preedit_keeps_text_and_reversed_selection() {
        let full = "a".repeat(BYTE_LIMIT);
        for input in ["𐐷", "👨‍👩‍👧‍👦", "\r\n\t", "e\u{301}"] {
            let mut edit = Edit::selected(full.clone());
            edit.anchor = BYTE_LIMIT;
            edit.cursor = BYTE_LIMIT - 1;
            edit.commit(None, input);
            assert_eq!(edit.text.len(), BYTE_LIMIT);
            assert_eq!((edit.anchor, edit.cursor), (BYTE_LIMIT, BYTE_LIMIT - 1));
            edit.compose(None, input, Some(0..usize::MAX));
            assert_eq!(edit.text.len(), BYTE_LIMIT);
            assert_eq!(edit.text, full);
            assert_eq!((edit.anchor, edit.cursor), (BYTE_LIMIT, BYTE_LIMIT - 1));
            assert!(edit.marked.is_none());
            assert!(!edit.cancel_composition());
        }
    }

    #[test]
    fn rejected_mark_update_still_allows_cancel_or_a_smaller_commit() {
        for next in ["cancel", "commit", "reject"] {
            let mut edit = Edit::selected("a".repeat(BYTE_LIMIT));
            edit.anchor = BYTE_LIMIT - 1;
            edit.compose(None, "b", None);
            edit.compose(None, "𐐷", None);
            assert!(edit.text.ends_with('b'));
            assert_eq!(edit.marked, Some(BYTE_LIMIT - 1..BYTE_LIMIT));
            match next {
                "cancel" => assert!(edit.cancel_composition()),
                "commit" => edit.commit(None, "c"),
                _ => edit.commit(None, "𐐷"),
            }
            assert_eq!(edit.text.len(), BYTE_LIMIT);
            assert!(edit.text.ends_with(if next == "commit" { 'c' } else { 'a' }));
            assert!(edit.marked.is_none());
            assert!(!edit.cancel_composition());
        }
    }

    #[test]
    fn duplicate_ime_cancel_keeps_selection_and_explicit_deletion_still_works() {
        let mut edit = Edit::selected("a𐐷b".into());
        edit.anchor = 5;
        edit.cursor = 1;
        edit.compose(None, "に", None);
        assert!(edit.cancel_composition());
        edit.commit(None, "");
        edit.compose(None, "", None);
        assert_eq!(edit.text, "a𐐷b");
        assert_eq!((edit.anchor, edit.cursor), (5, 1));
        edit.commit(Some(1..3), "");
        assert_eq!(edit.text, "ab");
    }

    #[test]
    fn explicit_mark_updates_share_the_original_cancel_snapshot() {
        let mut edit = Edit::selected("a𐐷b".into());
        edit.anchor = 5;
        edit.cursor = 1;
        edit.compose(Some(1..3), "に", None);
        edit.compose(Some(1..2), "日本", Some(0..1));
        edit.compose(Some(2..3), "本語", Some(0..2));
        assert_eq!(edit.text, "a日本語b");
        assert_eq!(edit.utf16(edit.marked.clone().unwrap()), 2..4);
        assert!(edit.cancel_composition());
        assert_eq!(edit.text, "a𐐷b");
        assert_eq!((edit.anchor, edit.cursor), (5, 1));
    }

    #[test]
    fn implicit_replacements_keep_graphemes_whole_without_rounding_platform_offsets() {
        for sample in ["e\u{301}", "👨‍👩‍👧‍👦", "🇦🇺", "בּ"] {
            let mut edit = Edit::selected(format!("a{sample}b"));
            let first = sample.chars().next().unwrap();
            edit.anchor = 1;
            edit.cursor = 1 + first.len_utf8();
            let exact = 1..1 + first.len_utf16();
            assert_eq!(edit.utf16(edit.selection()), exact);
            edit.compose(None, "X", None);
            assert_eq!(edit.text, "aXb");
            assert!(edit.cancel_composition());
            assert_eq!(edit.bytes(exact), edit.selection());
            edit.commit(None, "Y");
            assert_eq!(edit.text, "aYb");
        }
    }

    #[test]
    fn pending_preedit_accepts_a_smaller_update_and_remains_cancellable() {
        let mut edit = Edit::selected("x".repeat(BYTE_LIMIT));
        edit.anchor = BYTE_LIMIT - 1;
        edit.compose(None, "𐐷", None);
        assert!(edit.composing());
        assert!(edit.marked.is_none());
        edit.compose(None, "y", None);
        assert_eq!(edit.marked, Some(BYTE_LIMIT - 1..BYTE_LIMIT));
        assert!(edit.text.ends_with('y'));
        assert!(edit.cancel_composition());
        assert!(edit.text.ends_with('x'));
        assert_eq!(edit.selection(), BYTE_LIMIT - 1..BYTE_LIMIT);
        assert!(!edit.composing());
    }

    #[test]
    fn composed_decomposed_zwj_flags_and_bidi_mixed_text_navigation_and_deletion() {
        // Mixed LTR + RTL (Hebrew & Arabic) + composed/decomposed accents + ZWJ family + flags.
        let text = "abc é e\u{301} 👨‍👩‍👧‍👦 🇦🇺🇺🇸 שלום 123 مرحبا";
        let mut edit = Edit::selected(text.to_string());
        // Verify every char boundary round-trips cleanly through UTF-16 platform offsets.
        for (byte_idx, _) in edit.text.char_indices() {
            let r = byte_idx..edit.text.len();
            assert_eq!(edit.bytes(edit.utf16(r.clone())), r);
        }
        // Walk forward and backward by grapheme clusters across the entire mixed bidi string.
        let expected_starts: Vec<usize> = edit
            .text
            .grapheme_indices(true)
            .map(|(i, _)| i)
            .chain(std::iter::once(edit.text.len()))
            .collect();
        edit.navigate("home", false);
        assert_eq!(edit.cursor, 0);
        for &pos in expected_starts.iter().skip(1) {
            edit.navigate("right", false);
            assert_eq!(edit.cursor, pos);
        }
        for &pos in expected_starts.iter().rev().skip(1) {
            edit.navigate("left", false);
            assert_eq!(edit.cursor, pos);
        }
        // Reversed selection (anchor > cursor) spanning ZWJ emoji + both flags deletes atomically.
        let zwj_start = edit.text.find("👨‍👩‍👧‍👦").unwrap();
        let after_flags = edit.text.find(" שלום").unwrap();
        edit.anchor = after_flags;
        edit.cursor = zwj_start;
        assert!(edit.anchor > edit.cursor);
        assert_eq!(edit.selected_clusters(), zwj_start..after_flags);
        edit.delete(true);
        assert_eq!(edit.text, "abc é e\u{301}  שלום 123 مرحبا");
        assert_eq!(edit.cursor, zwj_start);
        assert_eq!(edit.anchor, zwj_start);
    }

    #[test]
    fn supplementary_plane_chars_at_8192_byte_boundary_and_paste_truncation() {
        // 𐐷 and 𝄞 are 4-byte UTF-8 (2 UTF-16 code units) supplementary plane scalars.
        // Test every alignment offset right up to BYTE_LIMIT (8188..=8192).
        for fill_len in [BYTE_LIMIT - 4, BYTE_LIMIT - 3, BYTE_LIMIT - 2, BYTE_LIMIT - 1, BYTE_LIMIT]
        {
            let mut edit = Edit::selected("a".repeat(fill_len));
            edit.navigate("end", false);
            edit.commit(None, "𐐷𝄞👨‍👩‍👧‍👦🇦🇺");
            assert!(edit.text.len() <= BYTE_LIMIT);
            assert!(edit.text.is_char_boundary(edit.cursor));
            if fill_len == BYTE_LIMIT - 4 {
                // Exactly 4 bytes left -> fits one 4-byte supplementary char, truncates the rest cleanly.
                assert_eq!(edit.text.len(), BYTE_LIMIT);
                assert!(edit.text.ends_with('𐐷'));
            } else {
                // Fewer than 4 bytes left -> first cluster cannot fit; buffer stays untouched.
                assert_eq!(edit.text.len(), fill_len);
            }
        }
        // Paste truncation on a multi-cluster paste preserves valid grapheme boundaries
        // and strips control characters without corrupting trailing surrogate pairs.
        let mut edit = Edit::selected("a".repeat(BYTE_LIMIT - 9));
        edit.navigate("end", false);
        edit.commit(None, "𐐷\r\n𝄞🇦🇺");
        // 𐐷 (4 bytes) + 𝄞 (4 bytes) = 8 bytes fit (total 8191); 🇦🇺 (8 bytes) is cleanly excluded.
        assert_eq!(edit.text.len(), BYTE_LIMIT - 1);
        assert!(edit.text.ends_with("𐐷𝄞"));
    }

    #[test]
    fn ime_composition_cancellation_restores_bidi_and_reversed_selection() {
        let original = "שלום 👨‍👩‍👧‍👦 🇺🇸 مرحبا".to_string();
        let mut edit = Edit::selected(original.clone());
        let start = original.find("👨‍👩‍👧‍👦").unwrap();
        let end = original.find(" مرحبا").unwrap();
        // Establish reversed selection (anchor > cursor).
        edit.anchor = end;
        edit.cursor = start;
        edit.compose(None, "に", None);
        assert!(edit.composing());
        edit.compose(None, "日本語", Some(1..2));
        assert!(edit.text.contains("日本語"));
        // Cancel via Escape (`cancel_composition`) restores exact text & reversed selection.
        assert!(edit.cancel_composition());
        assert_eq!(edit.text, original);
        assert_eq!((edit.anchor, edit.cursor), (end, start));
        assert!(!edit.composing());
        // Start again and cancel via empty commit(None, "") as Windows IME does on Escape.
        edit.compose(None, "テスト", Some(0..3));
        edit.commit(None, "");
        assert_eq!(edit.text, original);
        assert_eq!((edit.anchor, edit.cursor), (end, start));
        assert!(!edit.composing());
    }
}


//! Single source of truth for media and playlist extensions (`BUG-035`).
//!
//! Directly includes `native/src/library_extensions.h` so C++ (`library.h`)
//! and Rust (`axle_core`, `playback_client`, `ui_gpui`) can never drift.
#![forbid(unsafe_code)]

use std::path::Path;

/// Exact canonical extension expression shared with C++ `native/src/library_extensions.h`.
/// Left of `|` is audio; right of `|` is video.
pub const LIBRARY_EXTENSIONS_SPEC: &str = include!("../../src/library_extensions.h");

/// Supported playlist extensions (owned playlists use `.m3u8` / `.m3u`).
pub const PLAYLIST_EXTENSIONS: &[&str] = &["m3u", "m3u8"];

/// Extended external playlist formats recognized for inspection.
pub const EXTENDED_PLAYLIST_EXTENSIONS: &[&str] = &["m3u", "m3u8", "pls", "xspf"];

/// High-level media file classification by extension.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum ExtensionKind {
    Audio,
    Video,
    Playlist,
    Other,
}

fn split_groups() -> (&'static str, &'static str) {
    LIBRARY_EXTENSIONS_SPEC
        .split_once('|')
        .unwrap_or((LIBRARY_EXTENSIONS_SPEC, ""))
}

fn group_contains(group: &str, ext: &str) -> bool {
    let ext = ext.trim_start_matches('.');
    !ext.is_empty()
        && group
            .split_ascii_whitespace()
            .any(|candidate| candidate.eq_ignore_ascii_case(ext))
}

pub fn is_audio_extension(ext: &str) -> bool {
    group_contains(split_groups().0, ext)
}

pub fn is_video_extension(ext: &str) -> bool {
    group_contains(split_groups().1, ext)
}

pub fn is_media_extension(ext: &str) -> bool {
    is_audio_extension(ext) || is_video_extension(ext)
}

pub fn is_playlist_extension(ext: &str) -> bool {
    let ext = ext.trim_start_matches('.');
    !ext.is_empty()
        && PLAYLIST_EXTENSIONS
            .iter()
            .any(|candidate| candidate.eq_ignore_ascii_case(ext))
}

pub fn classify_extension(ext: &str) -> ExtensionKind {
    if is_audio_extension(ext) {
        ExtensionKind::Audio
    } else if is_video_extension(ext) {
        ExtensionKind::Video
    } else if is_playlist_extension(ext) {
        ExtensionKind::Playlist
    } else {
        ExtensionKind::Other
    }
}

pub fn classify_path(path: &Path) -> ExtensionKind {
    path.extension()
        .and_then(|e| e.to_str())
        .map_or(ExtensionKind::Other, classify_extension)
}

/// Iterate over canonical audio extension tokens.
pub fn audio_extensions() -> impl Iterator<Item = &'static str> {
    split_groups().0.split_ascii_whitespace()
}

/// Iterate over canonical video extension tokens.
pub fn video_extensions() -> impl Iterator<Item = &'static str> {
    split_groups().1.split_ascii_whitespace()
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::PathBuf;

    #[test]
    fn matches_cpp_library_extensions_header_verbatim() {
        let header = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
            .join("../src/library_extensions.h");
        let raw = std::fs::read_to_string(&header).expect("read library_extensions.h");
        let literal = raw
            .lines()
            .find_map(|line| {
                let t = line.trim();
                t.strip_prefix('"').and_then(|s| s.strip_suffix('"'))
            })
            .expect("quoted extension string in library_extensions.h");
        assert_eq!(LIBRARY_EXTENSIONS_SPEC, literal);

        let (audio, video) = literal.split_once('|').expect("audio|video separator");
        let expected_audio: Vec<_> = audio.split_ascii_whitespace().collect();
        let expected_video: Vec<_> = video.split_ascii_whitespace().collect();
        let actual_audio: Vec<_> = audio_extensions().collect();
        let actual_video: Vec<_> = video_extensions().collect();
        assert_eq!(actual_audio, expected_audio);
        assert_eq!(actual_video, expected_video);
        assert!(!actual_audio.is_empty() && !actual_video.is_empty());
        // No overlap between audio and video lists.
        for ext in &actual_audio {
            assert!(!is_video_extension(ext), "duplicate extension {ext}");
        }
    }

    #[test]
    fn classifies_audio_video_playlist_case_insensitively() {
        assert_eq!(classify_path(Path::new("track.FLAC")), ExtensionKind::Audio);
        assert_eq!(classify_path(Path::new("movie.MKV")), ExtensionKind::Video);
        assert_eq!(classify_path(Path::new("clip.m2ts")), ExtensionKind::Video);
        assert_eq!(classify_path(Path::new("mix.M3U8")), ExtensionKind::Playlist);
        assert_eq!(classify_path(Path::new("readme.txt")), ExtensionKind::Other);
        assert!(is_media_extension(".opus"));
        assert!(is_media_extension("av1"));
        assert!(!is_media_extension("exe"));
    }
}

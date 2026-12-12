use crate::ffi::*;
use std::{
    ffi::{OsString, c_void},
    os::windows::ffi::OsStringExt,
    path::{Path, PathBuf},
    time::SystemTime,
};

#[derive(Clone, Copy)]
#[repr(u32)]
pub enum Source {
    MusicFolders = 0,
    VideoFolders = 1,
    Music = 2,
    Video = 3,
    Queue = 4,
    Playlists = 5,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Sort {
    #[default]
    Ascending,
    Descending,
    Newest,
    Oldest,
}

impl Sort {
    pub const ALL: [Self; 4] = [
        Self::Ascending,
        Self::Descending,
        Self::Newest,
        Self::Oldest,
    ];

    pub fn label(self) -> &'static str {
        match self {
            Self::Ascending => "A–Z",
            Self::Descending => "Z–A",
            Self::Newest => "Newest first",
            Self::Oldest => "Oldest first",
        }
    }
}

#[derive(Clone)]
pub struct MediaItem {
    pub path: PathBuf,
    pub name: String,
    sort_name: String,
    pub modified: Option<SystemTime>,
}

pub fn media_title(path: &Path) -> String {
    path.file_stem()
        .unwrap_or(path.as_os_str())
        .to_string_lossy()
        .into_owned()
}

impl MediaItem {
    pub fn new(path: PathBuf) -> Self {
        let modified = std::fs::metadata(&path)
            .and_then(|metadata| metadata.modified())
            .ok();
        Self::with_modified(path, modified)
    }

    fn with_modified(path: PathBuf, modified: Option<SystemTime>) -> Self {
        let name = media_title(&path);
        Self {
            path,
            sort_name: name.to_lowercase(),
            name,
            modified,
        }
    }

    pub fn matches(&self, term: &str) -> bool {
        self.sort_name.contains(term)
    }

    pub fn sort(items: &mut [Self], order: Sort) {
        items.sort_by(|left, right| {
            let name = left.sort_name.cmp(&right.sort_name);
            let primary = match order {
                Sort::Ascending => name,
                Sort::Descending => name.reverse(),
                Sort::Newest => right.modified.cmp(&left.modified).then(name),
                Sort::Oldest => match (left.modified, right.modified) {
                    (Some(a), Some(b)) => a.cmp(&b).then(name),
                    (Some(_), None) => std::cmp::Ordering::Less,
                    (None, Some(_)) => std::cmp::Ordering::Greater,
                    (None, None) => name,
                },
            };
            primary.then_with(|| left.path.cmp(&right.path))
        });
    }
}

pub fn duration(runtime: &Path, path: &Path) -> Option<u64> {
    let runtime = wide(runtime).ok()?;
    let path = wide(path).ok()?;
    let millis = unsafe { mp_file_duration(runtime.as_ptr(), path.as_ptr()) };
    (millis != 0).then_some(millis)
}

unsafe extern "C" fn collect(output: *mut c_void, value: *const u16, length: usize) {
    if !output.is_null() && !value.is_null() && length != 0 && length <= isize::MAX as usize / 2 {
        let output = unsafe { &mut *output.cast::<Vec<OsString>>() };
        let bytes = unsafe { std::slice::from_raw_parts(value, length) };
        output.push(OsString::from_wide(bytes));
    }
}

fn records(call: impl FnOnce(Visitor, *mut c_void) -> bool) -> (bool, Vec<OsString>) {
    let mut output = Vec::new();
    let success = call(collect, (&raw mut output).cast());
    (success, output)
}

pub fn list(root: &Path, source: Source) -> Option<Vec<PathBuf>> {
    let root = wide(root).ok()?;
    let (success, output) =
        records(|visit, context| unsafe { mp_library_list(root.as_ptr(), source, visit, context) });
    success.then(|| output.into_iter().map(PathBuf::from).collect())
}

pub fn set_folder(root: &Path, audio: bool, add: bool, path: &Path) -> bool {
    let (Ok(root), Ok(path)) = (wide(root), wide(path)) else {
        return false;
    };
    unsafe { mp_library_folder(root.as_ptr(), audio, add, path.as_ptr()) }
}

fn with_entries<T>(
    entries: &[PathBuf],
    call: impl FnOnce(*const *const u16, usize) -> T,
) -> Result<T, &'static str> {
    if entries.len() > 10000 {
        return Err("Too many media entries.");
    }
    let entries: Vec<_> = entries.iter().map(wide).collect::<Result<_, _>>()?;
    let pointers: Vec<_> = entries.iter().map(|path| path.as_ptr()).collect();
    Ok(call(pointers.as_ptr(), pointers.len()))
}

pub struct LibrarySnapshot<T = PathBuf> {
    pub locations: [Vec<PathBuf>; 2],
    pub music: Vec<T>,
    pub videos: Vec<T>,
    pub playlists: Vec<PathBuf>,
    pub partial: bool,
    pub unavailable: usize,
    pub truncated: bool,
}

pub fn snapshot(root: &Path) -> Option<LibrarySnapshot> {
    snapshot_with(root, |path, _| path)
}

// FILETIME is measured from 1601 in 100 ns units. Split the conversion into
// seconds and a remainder so dates far from 1970 do not overflow u64 nanos.
fn scanned_time(ticks: u64) -> Option<SystemTime> {
    if ticks == 0 || ticks > i64::MAX as u64 {
        return None;
    }
    const UNIX: u64 = 116_444_736_000_000_000;
    let dt = ticks.abs_diff(UNIX);
    let elapsed = std::time::Duration::new(dt / 10_000_000, ((dt % 10_000_000) * 100) as u32);
    if ticks >= UNIX {
        SystemTime::UNIX_EPOCH.checked_add(elapsed)
    } else {
        SystemTime::UNIX_EPOCH.checked_sub(elapsed)
    }
}

pub fn snapshot_items(root: &Path) -> Option<LibrarySnapshot<MediaItem>> {
    snapshot_with(root, |path, ticks| MediaItem::with_modified(path, scanned_time(ticks)))
}

fn snapshot_with<T>(root: &Path, make: fn(PathBuf, u64) -> T) -> Option<LibrarySnapshot<T>> {
    struct Groups<T> {
        folders: [Vec<PathBuf>; 2],
        media: [Vec<T>; 2],
        playlists: Vec<PathBuf>,
        make: fn(PathBuf, u64) -> T,
    }
    unsafe extern "C" fn collect_group<T>(
        ctx: *mut c_void, kind: u32, ptr: *const u16, len: usize, ticks: u64,
    ) {
        if ctx.is_null() || ptr.is_null() || len == 0 || len > isize::MAX as usize / 2 {
            return;
        }
        // The synchronous visitor borrows this call's output only.
        let groups = unsafe { &mut *ctx.cast::<Groups<T>>() };
        let wide = unsafe { std::slice::from_raw_parts(ptr, len) };
        let path = PathBuf::from(OsString::from_wide(wide));
        match kind {
            0 | 1 => groups.folders[kind as usize].push(path),
            2 | 3 => groups.media[kind as usize - 2].push((groups.make)(path, ticks)),
            5 => groups.playlists.push(path),
            _ => {}
        }
    }
    let root = wide(root).ok()?;
    let mut groups = Groups {
        folders: Default::default(),
        media: Default::default(),
        playlists: Vec::new(),
        make,
    };
    let (mut unavailable, mut truncated) = (0, false);
    let success = unsafe {
        mp_library_snapshot_v2(
            root.as_ptr(),
            collect_group::<T>,
            (&raw mut groups).cast(),
            &mut unavailable,
            &mut truncated,
        )
    };
    let [music, videos] = groups.media;
    success.then_some(LibrarySnapshot {
        locations: groups.folders,
        music,
        videos,
        playlists: groups.playlists,
        partial: truncated || unavailable != 0,
        unavailable,
        truncated,
    })
}

/// None means publication failed. Some(false) means no recent was recorded.
pub fn commit_playback(
    root: &Path,
    opened: Option<&Path>,
    queue: Option<&[PathBuf]>,
) -> Option<bool> {
    let root = wide(root).ok()?;
    let file = opened.map(wide).transpose().ok()?;
    let mut remembered = false;
    let ok = with_entries(queue.unwrap_or_default(), |paths, count| unsafe {
        mp_commit_playback(
            root.as_ptr(),
            file.as_ref().map_or(std::ptr::null(), |p| p.as_ptr()),
            queue.is_some(),
            paths,
            count,
            &mut remembered,
        )
    })
    .ok()?;
    ok.then_some(remembered)
}

pub fn save_queue(root: &Path, entries: &[PathBuf]) -> bool {
    let Ok(root) = wide(root) else {
        return false;
    };
    with_entries(entries, |paths, count| unsafe {
        mp_write_queue(root.as_ptr(), paths, count)
    })
    .unwrap_or(false)
}

pub fn remember_recent(root: &Path, enabled: Option<bool>) -> Option<bool> {
    let root = wide(root).ok()?;
    let value = unsafe { mp_remember_recent(root.as_ptr(), enabled.map_or(-1, i32::from)) };
    (value != -1).then_some(value == 1)
}

pub fn playlist_entries(path: &Path) -> Option<Vec<PathBuf>> {
    let path = wide(path).ok()?;
    let (success, output) =
        records(|visit, context| unsafe { mp_read_playlist(path.as_ptr(), visit, context) });
    success.then(|| output.into_iter().map(PathBuf::from).collect())
}

pub fn playlist_matches(path: &Path, query: &str) -> bool {
    query.is_empty() || media_title(path).to_lowercase().contains(query)
}

/// The native playback parser rejects empty playlists along with broken ones.
/// Recognize a blank or header-only owned list so the UI can offer Add files.
/// Never expand paths here or use a partial list after a native parse failure.
pub fn owned_playlist_entries(path: &Path) -> Result<Vec<PathBuf>, &'static str> {
    use std::io::Read;

    if let Some(entries) = playlist_entries(path) {
        return Ok(entries);
    }
    // The native writer's empty file contains a header and a title of at most
    // 100 Unicode characters. Bound the fallback read even for malformed files.
    let mut header = String::new();
    let valid = std::fs::File::open(path)
        .and_then(|file| file.take(4097).read_to_string(&mut header))
        .is_ok_and(|size| size <= 4096);
    if valid
        && !header.contains('\0')
        && header
            .trim_start_matches('\u{feff}')
            .lines()
            .all(|line| line.is_empty() || line == "#EXTM3U" || line.starts_with("#PLAYLIST:"))
    {
        Ok(Vec::new())
    } else {
        Err("Could not read this playlist. Check the file and select it again.")
    }
}

pub fn create_playlist(root: &Path, title: &str) -> Result<PathBuf, String> {
    let root = wide(root)?;
    let title = wide(title).map_err(|_| "Enter a valid playlist name.")?;
    let (success, output) = records(|visit, context| unsafe {
        mp_create_playlist(root.as_ptr(), title.as_ptr(), visit, context)
    });
    let data = output.into_iter().next().unwrap_or_default();
    if success && !data.is_empty() {
        Ok(PathBuf::from(data))
    } else if data.is_empty() {
        Err("The playlist could not be created.".to_owned())
    } else {
        Err(data.to_string_lossy().into_owned())
    }
}

pub fn extend_playlist(root: &Path, path: &Path, entries: &[PathBuf]) -> Result<(), String> {
    let root = wide(root)?;
    let path = wide(path)?;
    let (success, output) = with_entries(entries, |paths, count| {
        records(|visit, context| unsafe {
            mp_edit_playlist(root.as_ptr(), path.as_ptr(), paths, count, visit, context)
        })
    })?;
    if success {
        Ok(())
    } else {
        Err(output.first().map_or_else(
            || "The playlist could not be updated.".to_owned(),
            |data| data.to_string_lossy().into_owned(),
        ))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    fn profile(label: &str) -> PathBuf {
        let dir = std::env::var_os("MEDIA_PLAYER_TEST_ROOT").expect("Set MEDIA_PLAYER_TEST_ROOT");
        let path = PathBuf::from(dir).join(format!("{label}-{}", std::process::id()));
        fs::create_dir(&path).unwrap();
        path
    }

    #[test]
    fn snapshot_preserves_the_sorted_path_timestamp_pair_without_reopening_files() {
        use std::time::Duration;
        let root = profile("snapshot-times");
        let media = root.join("input");
        fs::create_dir(&media).unwrap();
        for (name, seconds) in [("Zulu.mp4", 100), ("Alpha.mp4", 20), ("Music.wav", 35)] {
            let file = fs::File::create(media.join(name)).unwrap();
            file.set_modified(SystemTime::UNIX_EPOCH + Duration::from_secs(1_700_000_000 + seconds))
                .unwrap();
        }
        assert!(set_folder(&root, false, true, &media));
        assert!(set_folder(&root, true, true, &media));
        let data = snapshot_items(&root).unwrap();
        assert!(!data.partial);
        assert_eq!(data.music.len(), 1);
        assert_eq!(data.videos.len(), 2);
        assert_eq!(data.videos[0].name, "Alpha");
        assert_ne!(data.videos[0].modified, data.videos[1].modified);
        for item in data.music.iter().chain(&data.videos) {
            assert_eq!(item.modified, Some(fs::metadata(&item.path).unwrap().modified().unwrap()));
        }
        let plain = snapshot(&root).unwrap();
        assert_eq!(plain.videos, [media.join("Alpha.mp4"), media.join("Zulu.mp4")]);
        assert_eq!(plain.music, [media.join("Music.wav")]);
        assert_eq!(scanned_time(0), None);
        assert_eq!(scanned_time(u64::MAX), None);
        assert_eq!(scanned_time(116_444_735_999_999_999),
                   SystemTime::UNIX_EPOCH.checked_sub(Duration::from_nanos(100)));
        assert_eq!(scanned_time(116_444_736_000_000_001),
                   SystemTime::UNIX_EPOCH.checked_add(Duration::from_nanos(100)));
    }

    #[test]
    fn playlist_preserves_repeated_queue_slots_and_appended_items() {
        let root = profile("repeated-playlist");
        let first = root.join("Étude 🎵.wav");
        let second = root.join("Finale.wav");
        // Two one-sample mono PCM files. Reading a playlist must not open a decoder.
        let pcm = b"RIFF\x26\0\0\0WAVEfmt \x10\0\0\0\x01\0\x01\0\x40\x1f\0\0\x80\x3e\0\0\x02\0\x10\0data\x02\0\0\0\0\0";
        fs::write(&first, pcm).unwrap();
        fs::write(&second, pcm).unwrap();
        let slots = [first.clone(), second, first.clone(), first];
        assert!(save_queue(&root, &slots[..3]));
        let playlist = create_playlist(&root, "Encore").unwrap();
        let queue = list(&root, Source::Queue).unwrap();
        extend_playlist(&root, &playlist, &queue).unwrap();
        extend_playlist(&root, &playlist, &slots[3..]).unwrap();
        assert_eq!(playlist_entries(&playlist).unwrap(), slots);

        let before = fs::read(&playlist).unwrap();
        assert!(extend_playlist(&root, &playlist, &[PathBuf::from("one.wav\ntwo.wav")]).is_err());
        assert_eq!(fs::read(&playlist).unwrap(), before);
    }

    #[test]
    fn owned_playlist_distinguishes_empty_nested_and_invalid_files() {
        let root = profile("playlist-library");
        let playlist = create_playlist(&root, "SoirÉe 🎵").unwrap();
        assert!(playlist_matches(&playlist, "soirée"));
        assert!(!playlist_matches(&playlist, "morning"));
        assert!(owned_playlist_entries(&playlist).unwrap().is_empty());

        let nested = create_playlist(&root, "One").unwrap();
        fs::write(&nested, "finale.flac\n").unwrap();
        fs::write(&playlist, "One.m3u8\nOne.m3u8\n").unwrap();
        let track = playlist.with_file_name("finale.flac");
        assert_eq!(
            owned_playlist_entries(&playlist).unwrap(),
            [track.clone(), track]
        );
        // A bad second item must reject the entire playlist, including the first.
        for bad in [
            "One.m3u8\nmissing.m3u8",
            "SoirÉe 🎵.m3u8",
            "#PLAYLIST:bad\0",
        ] {
            fs::write(&playlist, bad).unwrap();
            assert!(owned_playlist_entries(&playlist).is_err(), "{bad}");
        }
    }
}

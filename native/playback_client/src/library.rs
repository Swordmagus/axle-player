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
    // SAFETY: wide rejects embedded NULs. Both terminated buffers outlive
    // the synchronous duration probe, which returns only a scalar.
    let millis = unsafe { mp_file_duration(runtime.as_ptr(), path.as_ptr()) };
    (millis != 0).then_some(millis)
}

/// # Safety
/// For a non-null, aligned span with a representable nonzero length the
/// bridge must provide one live, immutable allocation of that many WCHARs.
/// The allocation's actual bounds cannot be inferred from a raw address.
unsafe fn copy_record(value: *const u16, length: usize) -> Option<OsString> {
    let bytes = length.checked_mul(size_of::<u16>())?;
    if value.is_null() || !value.is_aligned() || length == 0 || bytes > isize::MAX as usize {
        return None;
    }
    value.addr().checked_add(bytes)?;
    // SAFETY: the visitor supplies a contiguous std::wstring for this call.
    // Alignment, byte size and address wrap were checked above. No borrow escapes.
    let units = unsafe { std::slice::from_raw_parts(value, length) };
    (!units.contains(&0)).then(|| OsString::from_wide(units))
}

/// # Safety
/// The bridge must return the exact context from records, exclusively and
/// synchronously, and pass a string meeting copy_record's span contract.
unsafe extern "C" fn collect(output: *mut c_void, value: *const u16, length: usize) {
    catch_ffi_callback(|| {
        let output = output.cast::<Option<Vec<OsString>>>();
        if output.is_null() || !output.is_aligned() {
            return;
        }
        // SAFETY: records owns this live Option and does not access it during
        // the bridge's serial visitor calls. The string is a separate allocation.
        let output = unsafe { &mut *output };
        if let Some(entries) = output {
            // SAFETY: the bridge borrows the unmodified WCHAR span until we return.
            if let Some(row) = unsafe { copy_record(value, length) } {
                entries.push(row);
            } else {
                // Never treat a malformed record as a successful shorter queue.
                *output = None;
            }
        }
    });
}

fn records(call: impl FnOnce(Visitor, *mut c_void) -> bool) -> (bool, Vec<OsString>) {
    let mut output = Some(Vec::<OsString>::new());
    let success = call(collect, (&raw mut output).cast());
    // A native failure may still carry a valid playlist error message.
    (success && output.is_some(), output.unwrap_or_default())
}

pub fn list(root: &Path, source: Source) -> Option<Vec<PathBuf>> {
    let root = wide(root).ok()?;
    let (success, output) = records(|visit, context| {
        // SAFETY: root owns a terminated path, Source matches LibraryList,
        // and the list visitor receives each borrowed path synchronously.
        unsafe { mp_library_list(root.as_ptr(), source, visit, context) }
    });
    success.then(|| output.into_iter().map(PathBuf::from).collect())
}

pub fn set_folder(root: &Path, audio: bool, add: bool, path: &Path) -> bool {
    let (Ok(root), Ok(path)) = (wide(root), wide(path)) else {
        return false;
    };
    // SAFETY: both terminated paths remain live while the native folder
    // update checks and copies them. It does not retain either pointer.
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
    // Own both levels until call returns. The bridge indexes only 0..count.
    let base = if pointers.is_empty() { std::ptr::null() } else { pointers.as_ptr() };
    Ok(call(base, pointers.len()))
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
        invalid: bool,
    }
    /// # Safety
    /// ctx must be this snapshot's exclusively borrowed Groups<T>, returned
    /// synchronously. ptr and len must meet copy_record's span contract.
    unsafe extern "C" fn collect_group<T>(
        ctx: *mut c_void, kind: u32, ptr: *const u16, len: usize, ticks: u64,
    ) {
        catch_ffi_callback(|| {
            let ctx = ctx.cast::<Groups<T>>();
            if ctx.is_null() || !ctx.is_aligned() {
                return;
            }
            // SAFETY: snapshot_with pairs this exact monomorphization with a
            // live Groups<T>. No other access occurs during the serial callback.
            let groups = unsafe { &mut *ctx };
            if groups.invalid || !matches!(kind, 0..=3 | 5) {
                groups.invalid = true;
                return;
            }
            // SAFETY: readLibrarySnapshot keeps each path alive throughout visitV2.
            let Some(row) = (unsafe { copy_record(ptr, len) }) else {
                groups.invalid = true;
                return;
            };
            let path = PathBuf::from(row);
            match kind {
                0 | 1 => groups.folders[kind as usize].push(path),
                2 | 3 => groups.media[kind as usize - 2].push((groups.make)(path, ticks)),
                5 => groups.playlists.push(path),
                _ => {}
            }
        });
    }
    let root = wide(root).ok()?;
    let mut groups = Groups {
        folders: Default::default(),
        media: Default::default(),
        playlists: Vec::new(),
        make,
        invalid: false,
    };
    let (mut unavailable, mut truncated) = (0, false);
    // SAFETY: root is terminated, and the separate counters and Groups<T>
    // remain writable until the last synchronous collect_group<T> returns.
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
    (success && !groups.invalid).then_some(LibrarySnapshot {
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
    // SAFETY: root and optional file own terminated strings. with_entries
    // owns count pointers and their strings until the commit finishes, and
    // remembered is an exclusive bool output. A missing file is null.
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
    // SAFETY: root and the counted array of terminated queue paths live
    // through publication. A zero count permits null and clears the queue.
    with_entries(entries, |paths, count| unsafe {
        mp_write_queue(root.as_ptr(), paths, count)
    })
    .unwrap_or(false)
}

pub fn remember_recent(root: &Path, enabled: Option<bool>) -> Option<bool> {
    let root = wide(root).ok()?;
    // SAFETY: root stays terminated and live for this synchronous call.
    // The bridge accepts -1 for a read and 0 or 1 for a preference update.
    let value = unsafe { mp_remember_recent(root.as_ptr(), enabled.map_or(-1, i32::from)) };
    match value {
        0 => Some(false),
        1 => Some(true),
        _ => None,
    }
}

pub fn playlist_entries(path: &Path) -> Option<Vec<PathBuf>> {
    let path = wide(path).ok()?;
    let (success, output) = records(|visit, context| {
        // SAFETY: path remains terminated for the entire parse. The native
        // reader visits its completed paths serially before releasing them.
        unsafe { mp_read_playlist(path.as_ptr(), visit, context) }
    });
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
    // SAFETY: the terminated root and title stay live until creation returns.
    // The path or diagnostic is copied during its synchronous visit.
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
        // SAFETY: root, playlist and the counted path array remain valid
        // for the edit. Zero entries are rejected before indexing. Any
        // diagnostic is borrowed only during the synchronous records visit.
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
    fn invalid_visitor_row_rejects_all_slots_but_native_diagnostics_survive() {
        let good = [65_u16, 66];
        let embedded_nul = [65_u16, 0, 66];
        for bad in [&embedded_nul[..], &[][..]] {
            let (ok, rows) = records(|visit, context| {
                for row in [&good[..], bad, &good[..]] {
                    // SAFETY: use the paired, exclusively borrowed context
                    // and live slices, including an empty but aligned span.
                    unsafe { visit(context, row.as_ptr(), row.len()) };
                }
                true
            });
            assert!(!ok && rows.is_empty());
        }
        let (ok, rows) = records(|visit, context| {
            // SAFETY: the array and records context outlive this one visit.
            unsafe { visit(context, good.as_ptr(), good.len()) };
            false
        });
        assert!(!ok);
        assert_eq!(rows, [OsString::from("AB")]);
    }

    #[test]
    fn queue_omission_and_explicit_empty_publication_remain_distinct() {
        let root = profile("empty-queue");
        let slots = [PathBuf::from("a.wav"), PathBuf::from("a.wav")];
        assert!(save_queue(&root, &slots));
        assert_eq!(commit_playback(&root, None, None), Some(false));
        assert_eq!(list(&root, Source::Queue).unwrap(), slots);
        assert_eq!(commit_playback(&root, None, Some(&[])), Some(false));
        assert!(list(&root, Source::Queue).unwrap().is_empty());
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

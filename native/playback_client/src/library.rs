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
    modified: Option<SystemTime>,
}

pub fn media_title(path: &Path) -> String {
    path.file_stem()
        .unwrap_or(path.as_os_str())
        .to_string_lossy()
        .into_owned()
}

impl MediaItem {
    pub fn new(path: PathBuf) -> Self {
        let name = media_title(&path);
        let modified = std::fs::metadata(&path)
            .and_then(|metadata| metadata.modified())
            .ok();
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
}

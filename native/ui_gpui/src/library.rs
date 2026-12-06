use std::{
    ffi::{OsString, c_void},
    os::windows::ffi::{OsStrExt, OsStringExt},
    path::{Path, PathBuf},
    time::SystemTime,
};

#[derive(Clone, Copy)]
#[repr(u32)]
pub enum Source {
    MusicFolders,
    VideoFolders,
    Music,
    Video,
    Queue,
    Playlists,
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

impl MediaItem {
    pub fn new(path: PathBuf) -> Self {
        let name = crate::media_title(&path).to_string();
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

type Visitor = unsafe extern "C" fn(*mut c_void, *const u16, usize);

unsafe extern "C" {
    fn mp_file_duration(runtime: *const u16, path: *const u16) -> u64;
    fn mp_library_list(
        root: *const u16,
        source: Source,
        visit: Visitor,
        output: *mut c_void,
    ) -> bool;
    fn mp_library_folder(root: *const u16, audio: bool, add: bool, path: *const u16) -> bool;
    fn mp_write_queue(root: *const u16, entries: *const *const u16, count: usize) -> bool;
    fn mp_remember_recent(root: *const u16, enabled: i32) -> i32;
    fn mp_read_playlist(path: *const u16, visit: Visitor, output: *mut c_void) -> bool;
    fn mp_create_playlist(
        root: *const u16,
        title: *const u16,
        visit: Visitor,
        output: *mut c_void,
    ) -> bool;
    fn mp_edit_playlist(
        root: *const u16,
        path: *const u16,
        entries: *const *const u16,
        count: usize,
        visit: Visitor,
        output: *mut c_void,
    ) -> bool;
}

fn wide(path: &Path) -> Vec<u16> {
    path.as_os_str().encode_wide().chain(Some(0)).collect()
}

pub fn duration(runtime: &Path, path: &Path) -> Option<u64> {
    let millis = unsafe { mp_file_duration(wide(runtime).as_ptr(), wide(path).as_ptr()) };
    (millis != 0).then_some(millis)
}

unsafe extern "C" fn collect(output: *mut c_void, value: *const u16, length: usize) {
    if !value.is_null() && length != 0 {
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
    let root = wide(root);
    let (success, output) =
        records(|visit, context| unsafe { mp_library_list(root.as_ptr(), source, visit, context) });
    success.then(|| output.into_iter().map(PathBuf::from).collect())
}

pub fn set_folder(root: &Path, audio: bool, add: bool, path: &Path) -> bool {
    unsafe { mp_library_folder(wide(root).as_ptr(), audio, add, wide(path).as_ptr()) }
}

fn with_entries<T>(entries: &[PathBuf], call: impl FnOnce(*const *const u16, usize) -> T) -> T {
    let entries: Vec<_> = entries.iter().map(|path| wide(path)).collect();
    let pointers: Vec<_> = entries.iter().map(|path| path.as_ptr()).collect();
    call(pointers.as_ptr(), pointers.len())
}

pub fn save_queue(root: &Path, entries: &[PathBuf]) -> bool {
    let root = wide(root);
    with_entries(entries, |paths, count| unsafe {
        mp_write_queue(root.as_ptr(), paths, count)
    })
}

pub fn remember_recent(root: &Path, enabled: Option<bool>) -> Option<bool> {
    let value = unsafe { mp_remember_recent(wide(root).as_ptr(), enabled.map_or(-1, i32::from)) };
    (value != -1).then_some(value == 1)
}

pub fn playlist_entries(path: &Path) -> Option<Vec<PathBuf>> {
    let path = wide(path);
    let (success, output) =
        records(|visit, context| unsafe { mp_read_playlist(path.as_ptr(), visit, context) });
    success.then(|| output.into_iter().map(PathBuf::from).collect())
}

pub fn create_playlist(root: &Path, title: &str) -> Result<PathBuf, String> {
    if title.contains('\0') {
        return Err("Enter a valid playlist name.".to_owned());
    }
    let root = wide(root);
    let title: Vec<_> = title.encode_utf16().chain(Some(0)).collect();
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
    let root = wide(root);
    let path = wide(path);
    let (success, output) = records(|visit, context| {
        with_entries(entries, |paths, count| unsafe {
            mp_edit_playlist(root.as_ptr(), path.as_ptr(), paths, count, visit, context)
        })
    });
    if success {
        Ok(())
    } else {
        Err(output.first().map_or_else(
            || "The playlist could not be updated.".to_owned(),
            |data| data.to_string_lossy().into_owned(),
        ))
    }
}

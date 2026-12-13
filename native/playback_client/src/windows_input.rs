//! The UI passes owned files and dedicated reader threads to these short
//! operations. It never passes a raw file or thread handle across this API.
use std::{
    fs, io,
    os::windows::{
        fs::{MetadataExt as _, OpenOptionsExt as _},
        io::AsRawHandle as _,
    },
    path::Path,
};

#[link(name = "user32")]
unsafe extern "system" {
    fn GetCapture() -> isize;
}

pub fn owns_mouse_capture(hwnd: usize) -> bool {
    // SAFETY: Win32 returns a borrowed HWND from the calling thread. Only
    // compare values. A null handle means there is no active mouse capture.
    hwnd != 0 && unsafe { GetCapture() } as usize == hwnd
}

pub fn cancel_reader(thread: &std::thread::JoinHandle<()>) -> io::Result<()> {
    unsafe extern "system" {
        fn CancelSynchronousIo(thread: *mut std::ffi::c_void) -> i32;
    }
    // SAFETY: the borrowed JoinHandle keeps this thread handle valid. No
    // buffer or handle is transferred, and completion still owns the slot.
    if unsafe { CancelSynchronousIo(thread.as_raw_handle()) } != 0 {
        return Ok(());
    }
    let e = io::Error::last_os_error();
    // ERROR_NOT_FOUND is the ordinary race with completion of the read.
    if e.raw_os_error() == Some(1168) {
        Ok(())
    } else {
        Err(e)
    }
}

#[derive(Eq, PartialEq)]
pub struct FileStamp {
    volume_id: u64,
    file_id: [u8; 16],
    change_time: i64,
    created: u64,
    modified: u64,
    length: u64,
}

impl FileStamp {
    pub fn read(path: &Path) -> Option<Self> {
        let file = fs::OpenOptions::new()
            .access_mode(0x80)
            .share_mode(7)
            .open(path)
            .ok()?;
        Self::from_file(&file)
    }

    pub fn from_file(file: &fs::File) -> Option<Self> {
        // File ID protects against a replacement with copied timestamps.
        // ChangeTime catches same-length edits with restored LastWriteTime.
        #[repr(C)]
        struct FileId {
            volume: u64,
            id: [u8; 16],
        }
        #[repr(C)]
        struct Basic {
            times: [i64; 4],
            attributes: u32,
        }
        unsafe extern "system" {
            fn GetFileInformationByHandleEx(
                file: *mut std::ffi::c_void,
                kind: i32,
                buffer: *mut std::ffi::c_void,
                bytes: u32,
            ) -> i32;
        }
        let m = file.metadata().ok()?;
        let mut id = FileId {
            volume: 0,
            id: [0; 16],
        };
        let mut basic = Basic {
            times: [0; 4],
            attributes: 0,
        };
        // SAFETY: the File keeps its handle open during both synchronous
        // queries. The two call sites pair FILE_ID_INFO / FILE_BASIC_INFO
        // with their exact Win32 class, alignment, writable size and lifetime.
        let info = |kind, pointer, size| unsafe {
            GetFileInformationByHandleEx(file.as_raw_handle(), kind, pointer, size) != 0
        };
        if !info(
            18,
            (&raw mut id).cast(),
            std::mem::size_of::<FileId>() as u32,
        ) || !info(
            0,
            (&raw mut basic).cast(),
            std::mem::size_of::<Basic>() as u32,
        ) || id.id == [0; 16]
            || basic.times[3] == 0
        {
            return None;
        }
        m.is_file().then(|| Self {
            volume_id: id.volume,
            file_id: id.id,
            change_time: basic.times[3],
            created: m.creation_time(),
            modified: m.last_write_time(),
            length: m.file_size(),
        })
    }
}

pub fn drive_type(drive: u8) -> u32 {
    unsafe extern "system" {
        fn GetDriveTypeW(root: *const u16) -> u32;
    }
    let root = [drive as u16, b':' as u16, b'\\' as u16, 0];
    // SAFETY: root is a local, nul-terminated UTF-16 drive root. GetDriveTypeW
    // reads it synchronously and takes neither ownership nor a write pointer.
    unsafe { GetDriveTypeW(root.as_ptr()) }
}

#[cfg(test)]
mod identity_tests {
    use super::*;
    use std::path::PathBuf;
    #[test]
    fn replacement_with_same_name_length_and_timestamp_invalidates_cached_probe() {
        let root = PathBuf::from(std::env::var_os("MEDIA_PLAYER_TEST_ROOT").unwrap());
        let old = root.join("same-name.mp4");
        let other = root.join("replacement.mp4");
        fs::write(&old, b"aaaa").unwrap();
        fs::write(&other, b"bbbb").unwrap();
        let stamp = fs::metadata(&old).unwrap().modified().unwrap();
        let replacement = fs::File::options().write(true).open(&other).unwrap();
        replacement.set_modified(stamp).unwrap();
        drop(replacement);
        let before = FileStamp::read(&old).unwrap();
        fs::rename(&other, &old).unwrap();
        let after = FileStamp::read(&old).unwrap();
        assert_eq!(before.length, after.length);
        assert_eq!(before.modified, after.modified);
        assert!(before.file_id != after.file_id && before != after);
    }
}

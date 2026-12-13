//! Process creation times for distinguishing an exited journal owner from a reused PID.
#[cfg(windows)]
mod platform {
    use std::ffi::c_void;
    type Handle = *mut c_void;
    #[repr(C)]
    #[derive(Default)]
    struct FileTime {
        low: u32,
        high: u32,
    }
    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn GetCurrentProcess() -> Handle;
        fn OpenProcess(access: u32, inherit: i32, pid: u32) -> Handle;
        fn CloseHandle(h: Handle) -> i32;
        fn GetProcessTimes(
            h: Handle,
            created: *mut FileTime,
            exit: *mut FileTime,
            kernel: *mut FileTime,
            user: *mut FileTime,
        ) -> i32;
        fn WaitForSingleObject(h: Handle, milliseconds: u32) -> u32;
    }
    fn creation(h: Handle) -> Option<u64> {
        let (mut created, mut exit, mut kernel, mut user) = (
            FileTime::default(),
            FileTime::default(),
            FileTime::default(),
            FileTime::default(),
        );
        // SAFETY: h is a live process handle or the current process pseudo-handle.
        // The four writable, distinct FILETIME values outlive the synchronous call.
        (unsafe { GetProcessTimes(h, &mut created, &mut exit, &mut kernel, &mut user) } != 0)
            .then_some((u64::from(created.high) << 32) | u64::from(created.low))
    }
    pub fn current() -> Option<u64> {
        // SAFETY: the current process pseudo-handle needs no close and stays valid here.
        creation(unsafe { GetCurrentProcess() })
    }
    pub fn gone(pid: u32, birth: u64) -> bool {
        // Only the PID and creation time recorded by this journal are checked.
        // Access denied or an unreadable creation time is not evidence of exit.
        // SAFETY: request only synchronization and limited query rights, without inheritance.
        let h = unsafe { OpenProcess(0x0010_0000 | 0x1000, 0, pid) };
        if h.is_null() {
            return std::io::Error::last_os_error().raw_os_error() == Some(87);
        }
        // SAFETY: the owned handle is open and has synchronization access.
        let exited =
            unsafe { WaitForSingleObject(h, 0) } == 0 || creation(h).is_some_and(|t| t != birth);
        // SAFETY: this is the sole close of the non-null OpenProcess result.
        unsafe {
            CloseHandle(h);
        }
        exited
    }
}
#[cfg(not(windows))]
mod platform {
    pub fn current() -> Option<u64> {
        None
    }
    pub fn gone(_: u32, _: u64) -> bool {
        false
    }
}
pub use platform::{current, gone};

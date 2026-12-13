//! Read-only system colors and an owner-thread cursor override for fullscreen video.
//! No HWND or cursor is retained. Never update a preference or the ShowCursor count.

use std::{ffi::c_void, ptr};

const SPI_GETHIGHCONTRAST: u32 = 0x0042;
const HCF_HIGHCONTRASTON: u32 = 1;
const IDC_ARROW: usize = 32512;

#[repr(C)]
struct HighContrast {
    size: u32,
    flags: u32,
    scheme: *mut u16,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct Point {
    x: i32,
    y: i32,
}

const _: () = assert!(size_of::<HighContrast>() == 8 + size_of::<*mut u16>());
const _: () = assert!(size_of::<Point>() == 8);

#[link(name = "user32")]
unsafe extern "system" {
    fn SystemParametersInfoW(action: u32, size: u32, data: *mut c_void, flags: u32) -> i32;
    fn GetSysColor(index: i32) -> u32;
    fn GetForegroundWindow() -> isize;
    fn GetWindowThreadProcessId(hwnd: isize, process: *mut u32) -> u32;
    fn GetCursorPos(point: *mut Point) -> i32;
    fn WindowFromPoint(point: Point) -> isize;
    fn GetCursor() -> usize;
    fn SetCursor(cursor: usize) -> usize;
    fn LoadCursorW(instance: usize, name: *const u16) -> usize;
}

#[link(name = "kernel32")]
unsafe extern "system" {
    fn GetCurrentThreadId() -> u32;
}

/// Windows high-contrast roles as 0xRRGGBB, without a toolkit-specific palette.
#[derive(Clone, Copy, PartialEq, Eq)]
pub struct ContrastColors {
    pub window: u32,
    pub window_text: u32,
    pub menu: u32,
    pub menu_text: u32,
    pub highlight: u32,
    pub highlight_text: u32,
    pub disabled: u32,
    pub button_face: u32,
}

impl ContrastColors {
    pub fn read() -> Option<Self> {
        let size = size_of::<HighContrast>() as u32;
        let mut contrast = HighContrast {
            size,
            flags: 0,
            scheme: ptr::null_mut(),
        };
        // SAFETY: SPI_GETHIGHCONTRAST writes a synchronous HIGHCONTRASTW
        // into the sized C-layout value. We never dereference its scheme.
        let ok = unsafe {
            SystemParametersInfoW(SPI_GETHIGHCONTRAST, size, (&raw mut contrast).cast(), 0)
        };
        if ok == 0 || contrast.flags & HCF_HIGHCONTRASTON == 0 {
            return None;
        }
        let color = |index| {
            // SAFETY: scalar COLOR_* indices return COLORREF by value.
            let [r, g, b, _] = unsafe { GetSysColor(index) }.to_le_bytes();
            u32::from_be_bytes([0, r, g, b])
        };
        Some(Self {
            window: color(5),
            window_text: color(8),
            menu: color(4),
            menu_text: color(7),
            highlight: color(13),
            highlight_text: color(14),
            disabled: color(17),
            button_face: color(15),
        })
    }
}

fn owned_pointer(hwnd: isize) -> Option<(i32, i32)> {
    if hwnd == 0 {
        return None;
    }
    let mut point = Point::default();
    let mut process = 0;
    // SAFETY: first compare the opaque candidate against the foreground
    // HWND returned by Windows. The two synchronous out parameters point
    // to live, initialized DWORD and POINT storage on this stack.
    let ours = unsafe {
        GetForegroundWindow() == hwnd
            && GetWindowThreadProcessId(hwnd, &mut process) == GetCurrentThreadId()
            && process == std::process::id()
            && GetCursorPos(&mut point) != 0
            && WindowFromPoint(point) == hwnd
    };
    ours.then_some((point.x, point.y))
}

/// Feed an owned pointer sample to the idle policy. Missing samples clear
/// idle state. Recheck ownership and movement after the caller's policy runs.
/// Returns whether this window should still consider the cursor hidden.
pub fn update_cursor(
    hwnd: usize,
    was_hidden: bool,
    should_hide: impl FnOnce(Option<(i32, i32)>) -> bool,
) -> bool {
    let hwnd = hwnd as isize;
    let point = owned_pointer(hwnd);
    let hide = should_hide(point);
    if point.is_none() || (!hide && !was_hidden) {
        return false;
    }
    // SAFETY: GetCursor only reads the calling thread's cursor handle.
    let hidden = unsafe { GetCursor() } == 0;
    if hide != hidden {
        if owned_pointer(hwnd) != point {
            return was_hidden;
        }
        // SAFETY: SetCursor accepts null to hide the cursor. IDC_ARROW is
        // a MAKEINTRESOURCEW identifier for a shared system cursor, never
        // a string to dereference or a handle to destroy.
        unsafe {
            if hide {
                SetCursor(0);
            } else {
                let arrow = LoadCursorW(0, ptr::without_provenance(IDC_ARROW));
                if arrow != 0 {
                    SetCursor(arrow);
                }
            }
        }
    }
    hide
}

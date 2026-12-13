//! Windows operations for the player's owned, nonactivating menu panes.
//! Handles are borrowed for a single call. Never send to a different process
//! or thread, even when a stale GPUI handle has been recycled by Windows.
use std::{ffi::c_void, mem::size_of};

#[repr(C)]
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct Rect {
    pub left: i32,
    pub top: i32,
    pub right: i32,
    pub bottom: i32,
}
#[repr(C)]
#[derive(Default)]
pub struct Point {
    pub x: i32,
    pub y: i32,
}
#[repr(C)]
#[derive(Default)]
struct MonitorInfo {
    bytes: u32,
    monitor: Rect,
    work: Rect,
    flags: u32,
}

#[link(name = "user32")]
unsafe extern "system" {
    fn SystemParametersInfoW(action: u32, parameter: u32, value: *mut c_void, flags: u32) -> i32;
    fn GetWindowThreadProcessId(hwnd: isize, pid: *mut u32) -> u32;
    fn GetForegroundWindow() -> isize;
    fn PostMessageW(hwnd: isize, message: u32, w: usize, l: isize) -> i32;
    fn ClientToScreen(hwnd: isize, point: *mut Point) -> i32;
    fn MonitorFromRect(rect: *const Rect, flags: u32) -> isize;
    fn GetMonitorInfoW(monitor: isize, info: *mut MonitorInfo) -> i32;
    fn SetWindowLongPtrW(hwnd: isize, index: i32, value: isize) -> isize;
    fn GetWindowLongPtrW(hwnd: isize, index: i32) -> isize;
    fn SetWindowPos(hwnd: isize, after: isize, x: i32, y: i32, cx: i32, cy: i32, flags: u32)
    -> i32;
    fn GetWindow(hwnd: isize, which: u32) -> isize;
    fn ShowWindow(hwnd: isize, show: i32) -> i32;
    fn IsWindowVisible(hwnd: isize) -> i32;
}
#[link(name = "dwmapi")]
unsafe extern "system" {
    fn DwmSetWindowAttribute(hwnd: isize, attribute: u32, data: *const c_void, len: u32) -> i32;
}
#[link(name = "kernel32")]
unsafe extern "system" {
    fn GetCurrentThreadId() -> u32;
    fn SetLastError(code: u32);
    fn GetLastError() -> u32;
}

fn owned_here(hwnd: isize) -> bool {
    if hwnd == 0 {
        return false;
    }
    let mut pid = 0;
    // SAFETY: Windows validates the opaque handle, pid is a live DWORD output.
    unsafe {
        GetWindowThreadProcessId(hwnd, &mut pid) == GetCurrentThreadId()
            && pid == std::process::id()
    }
}

pub fn submenu_delay_ms() -> u32 {
    let mut delay = 400u32;
    // SAFETY: SPI_GETMENUSHOWDELAY writes a single UINT synchronously.
    if unsafe { SystemParametersInfoW(0x006a, 0, (&raw mut delay).cast(), 0) } != 0 {
        delay
    } else {
        400
    }
}

/// Use exclusively for equality comparisons. A null result can be transient.
pub fn foreground() -> isize {
    // SAFETY: no arguments or retained resources.
    unsafe { GetForegroundWindow() }
}

pub fn client_origin(hwnd: isize) -> Option<Point> {
    let mut origin = Point::default();
    // SAFETY: the client is local, and the writable POINT lives through the call.
    (owned_here(hwnd) && unsafe { ClientToScreen(hwnd, &mut origin) } != 0).then_some(origin)
}

impl Rect {
    pub fn work_for(self) -> Option<Self> {
        let mut info = MonitorInfo {
            bytes: size_of::<MonitorInfo>() as u32,
            ..Default::default()
        };
        // SAFETY: both C layouts match the Win32 structures. No pointers escape.
        unsafe {
            let monitor = MonitorFromRect(&self, 2);
            (monitor != 0 && GetMonitorInfoW(monitor, &mut info) != 0).then_some(info.work)
        }
    }

    fn extent(self) -> Option<(i32, i32)> {
        let w = self.right.checked_sub(self.left)?;
        let h = self.bottom.checked_sub(self.top)?;
        (w > 0 && h > 0).then_some((w, h))
    }

    fn position(self, pane: isize, topmost: Option<bool>) -> bool {
        let Some((width, height)) = self.extent() else {
            return false;
        };
        let (after, flags) = if let Some(topmost) = topmost {
            (if topmost { -1 } else { -2 }, 0x10 | 0x20 | 0x200)
        } else {
            (0, 0x10 | 0x4 | 0x200) // NOACTIVATE | NOZORDER | NOOWNERZORDER
        };
        // SAFETY: this is a checked, owned popup. No pointers are passed.
        is_popup(pane)
            && unsafe { SetWindowPos(pane, after, self.left, self.top, width, height, flags) } != 0
    }

    pub fn reposition(self, pane: isize) -> bool {
        self.position(pane, None)
    }
}

fn is_popup(hwnd: isize) -> bool {
    // SAFETY: GW_OWNER inspects a window on this thread, without sending a message.
    owned_here(hwnd) && owned_here(unsafe { GetWindow(hwnd, 4) })
}

pub fn request_paint(hwnd: isize) -> bool {
    // SAFETY: WM_PAINT carries no pointers or borrowed payload.
    is_popup(hwnd) && unsafe { PostMessageW(hwnd, 0x000f, 0, 0) } != 0
}

pub fn hide(hwnd: isize) {
    if is_popup(hwnd) {
        // SAFETY: SW_HIDE is scoped to this thread's owned pane.
        unsafe {
            ShowWindow(hwnd, 0);
        }
    }
}

pub fn show_inactive(hwnd: isize) -> bool {
    if !is_popup(hwnd) {
        return false;
    }
    // SAFETY: SW_SHOWNOACTIVATE does not take keyboard focus. ShowWindow
    // returns the previous visibility, so query current visibility separately.
    unsafe {
        ShowWindow(hwnd, 4);
        IsWindowVisible(hwnd) != 0
    }
}

// Win32 returns zero both on failure and when the original value was zero.
fn window_long(hwnd: isize, field: i32, update: Option<isize>) -> Option<isize> {
    if !owned_here(hwnd) {
        return None;
    }
    // SAFETY: private callers pass only GWL_STYLE, GWL_EXSTYLE and
    // GWLP_HWNDPARENT. No user pointers or window procedures are installed.
    unsafe {
        SetLastError(0);
        let value = match update {
            None => GetWindowLongPtrW(hwnd, field),
            Some(value) => SetWindowLongPtrW(hwnd, field, value),
        };
        (value != 0 || GetLastError() == 0).then_some(value)
    }
}

pub fn attach(pane: isize, owner: isize, rect: Rect) -> bool {
    fn setup(pane: isize, owner: isize) -> Option<bool> {
        let topmost = window_long(owner, -20, None)? & 8 != 0;
        let style = window_long(pane, -16, None)?;
        if style & 0x4000_0000 != 0 {
            return None;
        } // Never reparent a child.
        window_long(pane, -8, Some(owner))?;
        // SAFETY: verify the top-level owner immediately after assignment.
        if unsafe { GetWindow(pane, 4) } != owner {
            return None;
        }
        window_long(
            pane,
            -16,
            Some((style & !0x00cf0000) | 0x80000000u32 as isize),
        )?;
        let extended = window_long(pane, -20, None)?;
        window_long(pane, -20, Some((extended & !0x00040000) | 0x08000080))?;
        Some(topmost)
    }
    if pane == owner || rect.extent().is_none() {
        return false;
    }
    let Some(topmost) = setup(pane, owner) else {
        return false;
    };
    let disabled = 1u32;
    let no_border = 0xffff_fffeu32;
    // SAFETY: both attributes take DWORDs copied synchronously. Border
    // suppression is cosmetic and unavailable on older Windows versions.
    unsafe {
        DwmSetWindowAttribute(pane, 2, (&raw const disabled).cast(), 4);
        DwmSetWindowAttribute(pane, 34, (&raw const no_border).cast(), 4);
    }
    rect.position(pane, Some(topmost))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reject_invalid_panes_and_dimensions_before_mutation() {
        let rect = Rect {
            left: -200,
            top: 40,
            right: -40,
            bottom: 96,
        };
        assert_eq!(rect.extent(), Some((160, 56)));
        assert_eq!(
            Rect {
                left: i32::MIN,
                right: i32::MAX,
                ..rect
            }
            .extent(),
            None
        );
        assert_eq!(Rect { bottom: 40, ..rect }.extent(), None);
        assert!(!attach(0, 0, rect));
        assert!(!attach(1, 1, rect));
        assert!(!attach(0, 1, rect));
        assert!(!rect.reposition(0));
        assert!(!request_paint(0));
        assert!(!show_inactive(0));
        assert!(client_origin(0).is_none());
    }
}

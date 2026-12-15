// SPDX-License-Identifier: Apache-2.0
use std::{
    collections::{BTreeMap, BTreeSet},
    fs::OpenOptions,
    io::Write,
    sync::RwLock,
    time::{Duration, Instant},
};

use windows::Win32::{
    Foundation::HWND,
    Graphics::{
        Dxgi::Common::{
            DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, DXGI_FORMAT, DXGI_FORMAT_R16G16B16A16_FLOAT,
        },
        Gdi::{HMONITOR, MONITOR_DEFAULTTONEAREST, MonitorFromWindow},
    },
};

use crate::video_plane::SceneHdrState;

// A handle is present only while its renderer owns a validated FP16 UI target.
static LINEAR_WINDOWS: RwLock<BTreeSet<usize>> = RwLock::new(BTreeSet::new());
// A handle is present only while active HDR video playback requests HDR UI
// composition (BUG-041 / BUG-042). Home, Library, Audio, and SDR playback stay
// on 8-bit BGRA8 to halve VRAM and shared system RAM.
static HDR_VIDEO_WINDOWS: RwLock<BTreeSet<usize>> = RwLock::new(BTreeSet::new());
static WINDOW_OUTPUTS: RwLock<BTreeMap<usize, (usize, OutputColor, Instant)>> =
    RwLock::new(BTreeMap::new());
const POLL_INTERVAL: Duration = Duration::from_secs(5);

impl crate::platform::WindowsPlatform {
    /// Last Windows display report for this window, in (DXGI color space, bits
    /// per color, HDR supported, HDR active) order. Unknown fields are -1.
    /// This reads the monitor cache used by the renderer; it never queries DXGI.
    pub fn window_output_color(hwnd: usize) -> Option<(i32, i32, i32, i32)> {
        if hwnd == 0 {
            return None;
        }
        // SAFETY: the nonzero HWND is an opaque token checked by USER32.
        // No window memory is dereferenced and no handle ownership transfers.
        let monitor = unsafe { MonitorFromWindow(HWND(hwnd as *mut _), MONITOR_DEFAULTTONEAREST) };
        let outputs = WINDOW_OUTPUTS
            .read()
            .unwrap_or_else(|lock| lock.into_inner());
        let &(id, profile, checked) = outputs.get(&hwnd)?;
        if id == 0 || id != monitor.0 as usize || checked.elapsed() > POLL_INTERVAL {
            return None;
        }
        Some((
            profile.dxgi_space,
            profile.bits,
            profile.hdr_supported,
            profile.hdr_active,
        ))
    }
}

/// Requests HDR UI composition for `hwnd` while active HDR video playback is
/// running on an HDR-active display, or demotes back to 8-bit BGRA8 on
/// Stop/Home/Library/SDR playback. Returns true if the requested state changed.
pub fn set_hdr_video_active(hwnd: usize, active: bool) -> bool {
    if hwnd == 0 {
        return false;
    }
    let mut windows = HDR_VIDEO_WINDOWS
        .write()
        .unwrap_or_else(|lock| lock.into_inner());
    if active {
        windows.insert(hwnd)
    } else {
        windows.remove(&hwnd)
    }
}

/// Whether active HDR video playback currently requests HDR UI composition for
/// `hwnd`.
pub fn hdr_video_active(hwnd: usize) -> bool {
    if hwnd == 0 {
        return false;
    }
    HDR_VIDEO_WINDOWS
        .read()
        .unwrap_or_else(|lock| lock.into_inner())
        .contains(&hwnd)
}

pub(crate) fn clear_hdr_video_active(hwnd: usize) {
    if hwnd != 0 {
        HDR_VIDEO_WINDOWS
            .write()
            .unwrap_or_else(|lock| lock.into_inner())
            .remove(&hwnd);
    }
}

/// Whether the current UI target for this window blends colors in linear scRGB.
/// Unknown HWNDs and windows using the 8-bit BGRA8 SDR target return false.
pub fn uses_linear_composition(hwnd: usize) -> bool {
    LINEAR_WINDOWS
        .read()
        .unwrap_or_else(|lock| lock.into_inner())
        .contains(&hwnd)
}

pub(crate) fn set_linear_composition(hwnd: HWND, enabled: bool) -> bool {
    let id = hwnd.0 as usize;
    let mut windows = LINEAR_WINDOWS
        .write()
        .unwrap_or_else(|lock| lock.into_inner());
    if enabled {
        windows.insert(id)
    } else {
        windows.remove(&id)
    }
}

#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq)]
pub(crate) struct OutputColor {
    dxgi_space: i32,
    bits: i32,
    hdr_supported: i32,
    hdr_active: i32,
    sdr_white: i32,
    max_nits: i32,
    high_contrast: i32,
}

// SAFETY: OutputColor is the seven consecutive signed 32-bit fields of
// display_color.cpp. The query initializes all fields and retains no pointer.
unsafe extern "C" {
    fn gpui_query_output_color(monitor: HMONITOR, output: *mut OutputColor);
}

impl OutputColor {
    pub(crate) fn white_scale(self) -> Option<f32> {
        (self.hdr_active == 1
            && self.bits >= 10
            && self.dxgi_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020.0
            && (1000..=125_000).contains(&self.sdr_white))
            // In linear scRGB, 1.0 = 80 nits. Windows expresses SDR white
            // in thousandths of this unit for the active monitor. The recorded
            // 240-nit desktop is 3000, not a universal display calibration.
            .then_some(self.sdr_white as f32 / 1000.0)
    }

    pub(crate) fn report(
        self,
        hwnd: HWND,
        texture: DXGI_FORMAT,
        surface: Option<DXGI_FORMAT>,
        white: f32,
        reason: &str,
    ) {
        let Some(path) = std::env::var_os("MEDIA_PLAYER_COLOR_TRACE") else {
            return;
        };
        if let Ok(mut file) = OpenOptions::new().create(true).append(true).open(path) {
            let contract = if white > 0.0 { "linear-scRGB" } else { "sRGB" };
            // Virtual surfaces have no DXGI color-space getter. Record their format
            // read from the actual BeginDraw texture, and distinguish its contract.
            let _ = writeln!(
                file,
                "pid={} hwnd={:?} ui_texture_dxgi={} dcomp_texture_dxgi={} ui_encoding={} output_dxgi_color_space={} output_bits={} hdr_supported={} hdr_active={} sdr_white_millinits={} selected_hdr_white_nits={} peak_nits={} reason={}",
                std::process::id(),
                hwnd.0,
                texture.0,
                surface.map_or(-1, |f| f.0),
                contract,
                self.dxgi_space,
                self.bits,
                self.hdr_supported,
                self.hdr_active,
                if self.sdr_white < 0 {
                    -1
                } else {
                    self.sdr_white * 80
                },
                white * 80.0,
                self.max_nits,
                reason
            );
        }
    }
}

#[derive(Default)]
pub(crate) struct ColorMonitor {
    hwnd: usize,
    monitor: usize,
    last_check: Option<Instant>,
    profile: Option<OutputColor>,
    last_hdr_video: bool,
}

impl ColorMonitor {
    pub(crate) fn invalidate(&mut self) {
        self.last_check = None;
        WINDOW_OUTPUTS
            .write()
            .unwrap_or_else(|lock| lock.into_inner())
            .remove(&self.hwnd);
    }

    fn wants_hdr_ui(hwnd: HWND) -> bool {
        let id = hwnd.0 as usize;
        match crate::video_plane::scene_hdr_state(hwnd) {
            // Home, Library, Audio, Stop, and popups have no active video plane
            // and always use 8-bit BGRA8.
            SceneHdrState::NoVideoPlane => false,
            SceneHdrState::VideoPlane { hdr_video } => hdr_video || hdr_video_active(id),
            // Standalone/unregistered windows honor explicit HDR opt-in only.
            SceneHdrState::Unregistered => hdr_video_active(id),
        }
    }

    pub(crate) fn poll(&mut self, hwnd: HWND) -> Option<(OutputColor, bool)> {
        // SAFETY: the renderer supplies the live window token on its UI thread.
        // The returned monitor is borrowed for this synchronous output query.
        let monitor = unsafe { MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) };
        let id = monitor.0 as usize;
        let moved = self.monitor != id;
        let want_hdr = Self::wants_hdr_ui(hwnd);
        let hdr_toggled = want_hdr != self.last_hdr_video;
        let now = Instant::now();
        if !moved
            && self
                .last_check
                .is_some_and(|last| now - last < POLL_INTERVAL)
        {
            if hdr_toggled && let Some(cached) = self.profile {
                self.last_hdr_video = want_hdr;
                return Some((cached, want_hdr));
            }
            return None;
        }
        let mut profile = OutputColor::default();
        // SAFETY: a null monitor is accepted. The sole mutable reference is
        // valid throughout this call and the native function takes no ownership.
        unsafe { gpui_query_output_color(monitor, &mut profile) };
        let changed = moved || self.profile != Some(profile) || self.last_check.is_none();
        self.monitor = id;
        self.hwnd = hwnd.0 as usize;
        self.last_hdr_video = want_hdr;
        WINDOW_OUTPUTS
            .write()
            .unwrap_or_else(|lock| lock.into_inner())
            .insert(self.hwnd, (id, profile, now));
        self.profile = Some(profile);
        self.last_check = Some(now);
        (changed || hdr_toggled).then_some((profile, want_hdr))
    }
}

impl Drop for ColorMonitor {
    fn drop(&mut self) {
        self.invalidate();
    }
}

// RgbaImage is an SDR byte API. Restore its premultiplied sRGB representation
// from the FP16 readback, using the same paper white as the render.
#[cfg(feature = "test-support")]
pub(crate) fn read_rgba16(src: &[u8], dest: &mut [u8], white: f32) {
    fn half(lo: u8, hi: u8) -> f32 {
        let b = u16::from_le_bytes([lo, hi]);
        let e = i32::from((b >> 10) & 31);
        let m = u32::from(b & 1023);
        if b & 0x8000 != 0 {
            return 0.0;
        }
        if e == 0 {
            m as f32 / 16_777_216.0
        } else if e == 31 {
            0.0
        } else {
            f32::from_bits(((e + 112) as u32) << 23 | (m << 13))
        }
    }
    for (s, d) in src.chunks_exact(8).zip(dest.chunks_exact_mut(4)) {
        let a = half(s[6], s[7]).clamp(0.0, 1.0);
        d[3] = (a * 255.0).round() as u8;
        for i in 0..3 {
            let x = if a > 0.0 {
                half(s[2 * i], s[2 * i + 1]) / (a * white)
            } else {
                0.0
            };
            let srgb = if x <= 0.0031308 {
                12.92 * x
            } else {
                1.055 * x.powf(1.0 / 2.4) - 0.055
            };
            d[i] = (srgb.clamp(0.0, 1.0) * a * 255.0).round() as u8;
        }
    }
}

pub(crate) fn hdr_format(format: DXGI_FORMAT) -> bool {
    format == DXGI_FORMAT_R16G16B16A16_FLOAT
}

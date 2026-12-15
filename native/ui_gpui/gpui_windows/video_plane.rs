// SPDX-License-Identifier: Apache-2.0
// DirectComposition playback layer for the pinned GPUI Windows renderer.
use std::{
    cell::{Cell, RefCell},
    collections::HashMap,
    fs::File,
    io::{BufWriter, Write},
    rc::{Rc, Weak},
    sync::OnceLock,
    time::Duration,
};

use anyhow::Result;
use windows::Win32::{
    Foundation::{HANDLE, HWND, POINT},
    Graphics::{
        Direct3D11::{D3D11_BOX, ID3D11DeviceContext, ID3D11Resource},
        DirectComposition::{
            IDCompositionDevice, IDCompositionRectangleClip, IDCompositionSurface,
            IDCompositionVisual,
        },
        Dwm::{DWM_TIMING_INFO, DwmGetCompositionTimingInfo},
        Dxgi::Common::{
            DXGI_ALPHA_MODE_IGNORE, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT,
        },
    },
    System::{
        LibraryLoader::{GetModuleHandleW, GetProcAddress},
        Performance::{QueryPerformanceCounter, QueryPerformanceFrequency},
    },
};
use windows_numerics::Matrix3x2;

/// A decoder-owned composition surface. Coordinates are physical window pixels.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct VideoPlane {
    pub handle: usize,
    pub generation: u64,
    pub source_width: u32,
    pub source_height: u32,
    pub viewport: VideoViewport,
}

// The Iced client and the patched GPUI renderer use the same fit calculation.
#[path = "player_viewport.rs"]
mod viewport;
pub use viewport::{PictureRect, VideoViewport};
#[path = "window_corners.rs"]
mod window_corners;
use window_corners::WindowCorners;

pub const LIBRARY_MATTE_RGB: u32 = 0x24_2528;
const LIGHT_LIBRARY_MATTE_RGB: u32 = 0xf6_f6f7;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
enum WindowMatte {
    #[default]
    Playback,
    DarkLibrary,
    LightLibrary,
    Transparent,
}

impl WindowMatte {
    fn rgb(self) -> Option<u32> {
        match self {
            Self::Playback => Some(0),
            Self::DarkLibrary => Some(LIBRARY_MATTE_RGB),
            Self::LightLibrary => Some(LIGHT_LIBRARY_MATTE_RGB),
            Self::Transparent => None,
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct VideoScene {
    pub plane: Option<VideoPlane>,
    matte: WindowMatte,
    corner_radius: f32,
    hdr_video: bool,
}

impl VideoScene {
    pub fn transparent_popup() -> Self {
        Self {
            matte: WindowMatte::Transparent,
            ..Default::default()
        }
    }

    pub fn playback(plane: Option<VideoPlane>) -> Self {
        Self {
            plane,
            matte: WindowMatte::Playback,
            corner_radius: 0.0,
            hdr_video: false,
        }
    }

    pub fn library(plane: Option<VideoPlane>, light: bool) -> Self {
        Self {
            plane,
            corner_radius: 0.0,
            matte: if light {
                WindowMatte::LightLibrary
            } else {
                WindowMatte::DarkLibrary
            },
            hdr_video: false,
        }
    }

    pub fn with_corner_radius(mut self, radius: f32) -> Self {
        self.corner_radius = radius;
        self
    }

    /// Marks whether the active video plane carries HDR content so the UI
    /// surface promotes to linear scRGB only during active HDR video playback
    /// and demotes cleanly back to 8-bit BGRA8 on Stop/Home/SDR.
    pub fn with_hdr_video(mut self, hdr_video: bool) -> Self {
        self.hdr_video = hdr_video && self.plane.is_some();
        self
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum SceneHdrState {
    Unregistered,
    NoVideoPlane,
    VideoPlane { hdr_video: bool },
}

thread_local! {
    static VIDEO_SCENES: RefCell<HashMap<usize, VideoScene>> = RefCell::new(HashMap::new());
    static PRESENTATION_PROBES: RefCell<HashMap<usize, Weak<Cell<PresentationStats>>>> = RefCell::new(HashMap::new());
}

#[derive(Default, Clone, Copy)]
pub struct PresentationStats {
    pub accepted: u64,
    pub failed: u64,
    pub device_losses: u64,
    pub last_code: Option<i32>,
    pub last_site: Option<&'static std::panic::Location<'static>>,
}

/// Counts renderer submissions for the owning HWND. A submission cannot prove
/// physical scan-out. Register only the player window, never its transient menus.
pub struct PresentationProbe {
    hwnd: usize,
    stats: Rc<Cell<PresentationStats>>,
}

impl PresentationProbe {
    pub fn new(hwnd: usize) -> Self {
        let stats = Rc::new(Cell::new(PresentationStats::default()));
        PRESENTATION_PROBES.with_borrow_mut(|p| p.insert(hwnd, Rc::downgrade(&stats)));
        Self { hwnd, stats }
    }

    pub fn read(&self) -> PresentationStats {
        self.stats.get()
    }
}

impl Drop for PresentationProbe {
    fn drop(&mut self) {
        PRESENTATION_PROBES.with_borrow_mut(|p| {
            if p.get(&self.hwnd)
                .is_some_and(|w| w.ptr_eq(&Rc::downgrade(&self.stats)))
            {
                p.remove(&self.hwnd);
            }
        });
    }
}

#[track_caller]
pub(crate) fn observe_presentation(hwnd: HWND, failure: Option<(bool, Option<i32>)>) {
    let site = std::panic::Location::caller();
    PRESENTATION_PROBES.with_borrow(|p| {
        if let Some(slot) = p.get(&(hwnd.0 as usize)).and_then(Weak::upgrade) {
            let mut stats = slot.get();
            if let Some((lost, code)) = failure {
                stats.failed += 1;
                stats.device_losses += u64::from(lost);
                stats.last_code = code;
                stats.last_site = Some(site);
            } else {
                stats.accepted += 1;
            }
            slot.set(stats);
        }
    });
}

/// Publish on the window's UI thread before the next GPUI draw. The caller keeps
/// the handle alive through import, and clears the entry when closing.
pub fn set_video_scene(hwnd: usize, scene: Option<VideoScene>) {
    let has_plane = scene
        .and_then(|s| s.plane)
        .is_some_and(|p| p.handle != 0 && p.source_width != 0 && p.source_height != 0);
    if !has_plane {
        // Stop, Home, Library, Audio, and popup scenes have no active video
        // plane: demote any HDR UI surface request back to 8-bit BGRA8.
        crate::display_color::clear_hdr_video_active(hwnd);
    }
    VIDEO_SCENES.with_borrow_mut(|scenes| match scene {
        Some(scene) => {
            scenes.insert(hwnd, scene);
        }
        None => {
            scenes.remove(&hwnd);
        }
    });
}

pub(crate) fn scene_hdr_state(hwnd: HWND) -> SceneHdrState {
    VIDEO_SCENES.with_borrow(|scenes| match scenes.get(&(hwnd.0 as usize)) {
        None => SceneHdrState::Unregistered,
        Some(scene) => {
            let has_plane = scene
                .plane
                .is_some_and(|p| p.handle != 0 && p.source_width != 0 && p.source_height != 0);
            if has_plane {
                SceneHdrState::VideoPlane {
                    hdr_video: scene.hdr_video,
                }
            } else {
                SceneHdrState::NoVideoPlane
            }
        }
    })
}

type WaitForClock = unsafe extern "system" fn(u32, *const HANDLE, u32) -> u32;

// Older Windows releases still support the original DirectComposition path.
fn compositor_clock() -> Option<WaitForClock> {
    static CLOCK: OnceLock<Option<WaitForClock>> = OnceLock::new();
    // SAFETY: `dcomp.dll` is already loaded in-process by DirectComposition, and
    // `DCompositionWaitForCompositorClock` has the exact Win32 ABI signature
    // `DWORD WINAPI (DWORD, const HANDLE*, DWORD)` matching `WaitForClock`.
    *CLOCK.get_or_init(|| unsafe {
        let module = GetModuleHandleW(windows::core::w!("dcomp.dll")).ok()?;
        let address = GetProcAddress(
            module,
            windows::core::s!("DCompositionWaitForCompositorClock"),
        )?;
        Some(std::mem::transmute::<
            unsafe extern "system" fn() -> isize,
            WaitForClock,
        >(address))
    })
}

pub(crate) struct ResizeClockSample {
    begin: i64,
    end: i64,
    timeout_ms: Option<u32>,
    status: Option<u32>,
    fallback: Option<DwmClockSample>,
}

struct DwmClockSample {
    source: &'static str,
    hresult: i32,
    before: (u64, u64),
    after: (u64, u64),
}

fn desktop_timing() -> windows::core::Result<DWM_TIMING_INFO> {
    let mut timing = DWM_TIMING_INFO {
        cbSize: std::mem::size_of::<DWM_TIMING_INFO>() as u32,
        ..Default::default()
    };
    // SAFETY: `HWND::default()` (null) queries desktop-wide DWM timing into
    // our stack-allocated `timing` struct whose `cbSize` is initialized.
    unsafe { DwmGetCompositionTimingInfo(HWND::default(), &mut timing) }?;
    Ok(timing)
}

impl DwmClockSample {
    fn wait(begin: i64) -> Self {
        let mut sample = Self {
            source: "dwm_unavailable",
            hresult: 0,
            before: (0, 0),
            after: (0, 0),
        };
        let mut hz = 0;
        // SAFETY: `&mut hz` points to valid initialized stack storage for the
        // duration of the synchronous Win32 QPC frequency query.
        if let Err(error) = unsafe { QueryPerformanceFrequency(&mut hz) } {
            sample.hresult = error.code().0;
            return sample;
        }
        let Ok(hz) = u64::try_from(hz) else {
            return sample;
        };
        let timing = match desktop_timing() {
            Ok(timing) => timing,
            Err(error) => {
                sample.hresult = error.code().0;
                return sample;
            }
        };
        if hz == 0 || begin <= 0 {
            return sample;
        }
        let measured_period = |numerator: u32, denominator: u32| {
            hz.saturating_mul(u64::from(denominator))
                .checked_div(u64::from(numerator))
                .unwrap_or(0)
        };
        let nominal = measured_period(
            timing.rateRefresh.uiNumerator,
            timing.rateRefresh.uiDenominator,
        );
        let mut refresh = timing.qpcRefreshPeriod;
        if refresh < hz / 1000 || refresh > hz / 20 {
            refresh = nominal;
        }
        let compose = measured_period(
            timing.rateCompose.uiNumerator,
            timing.rateCompose.uiDenominator,
        );
        if refresh == 0 || refresh > hz / 20 {
            return sample;
        }
        let deadline =
            (begin as u64).saturating_add(refresh.max(compose).saturating_mul(2).min(hz / 20));
        let vblank = (timing.cRefresh, timing.qpcVBlank);
        let frame = (timing.cFrame, timing.qpcCompose);
        sample.before = vblank;
        sample.after = vblank;
        sample.source = "dwm_no_progress";
        // Wake at the next estimated display phase, then require both an actual
        // counter increment and a new QPC timestamp. An estimate alone never
        // certifies synchronization. The total budget is two measured periods.
        let origin = if vblank.1 > 0 { vblank.1 } else { frame.1 };
        loop {
            let now = ResizeTrace::stamp() as u64;
            if now >= deadline {
                break;
            }
            let phase = if origin > now {
                (origin - now).min(refresh)
            } else {
                refresh - (now - origin) % refresh
            };
            let ticks = phase.min(deadline - now);
            std::thread::sleep(Duration::from_nanos(
                ticks.saturating_mul(1_000_000_000).div_ceil(hz),
            ));
            let next = match desktop_timing() {
                Ok(timing) => timing,
                Err(error) => {
                    sample.source = "dwm_unavailable";
                    sample.hresult = error.code().0;
                    break;
                }
            };
            let next_vblank = (next.cRefresh, next.qpcVBlank);
            let next_frame = (next.cFrame, next.qpcCompose);
            sample.after = next_vblank;
            let advanced = |new: (u64, u64), old: (u64, u64)| {
                new.0 > old.0 && new.1 > old.1 && new.1 >= begin as u64
            };
            if advanced(next_frame, frame) {
                sample.source = "dwm_composition";
                sample.before = frame;
                sample.after = next_frame;
                break;
            }
            if advanced(next_vblank, vblank) {
                sample.source = "dwm_vblank";
                break;
            }
        }
        sample
    }
}

impl ResizeClockSample {
    pub(crate) fn wait(device: &IDCompositionDevice) -> Self {
        let begin = ResizeTrace::stamp();
        // SAFETY: `device` is a live IDCompositionDevice owned by the renderer.
        let rate = unsafe { device.GetFrameStatistics() }
            .ok()
            .map(|s| s.currentCompositionRate);
        let timeout_ms = rate.and_then(|r| {
            if r.Numerator == 0 || r.Denominator == 0 {
                return None;
            }
            // One measured interval, with an upper bound for a stalled display.
            Some(
                (1000 * u64::from(r.Denominator))
                    .div_ceil(u64::from(r.Numerator))
                    .min(50) as u32,
            )
        });
        let status = timeout_ms.zip(compositor_clock()).map(|(timeout, wait)| {
            // SAFETY: `wait` is the verified `DCompositionWaitForCompositorClock`
            // function pointer; passing count=0 and null handles is documented by
            // Win32 to wait solely for the next compositor clock tick.
            unsafe { wait(0, std::ptr::null(), timeout) }
        });
        let fallback = (status != Some(0)).then(|| DwmClockSample::wait(begin));
        Self {
            begin,
            end: ResizeTrace::stamp(),
            timeout_ms,
            status,
            fallback,
        }
    }

    fn csv(&self) -> String {
        let timeout = self.timeout_ms.map(|v| v.to_string()).unwrap_or_default();
        let status = self.status.map(|v| v.to_string()).unwrap_or_default();
        let fallback = self.fallback.as_ref().map_or_else(
            || "compositor_clock,,,,,".to_owned(),
            |s| {
                format!(
                    "{},{},{},{},{},{}",
                    s.source, s.hresult, s.before.0, s.before.1, s.after.0, s.after.1
                )
            },
        );
        format!("{},{},{timeout},{status},{fallback}", self.begin, self.end)
    }
}

pub(crate) struct ResizeTrace {
    log: BufWriter<File>,
    size: (u32, u32),
    remaining: u8,
    clock: Option<ResizeClockSample>,
}

impl ResizeTrace {
    pub(crate) fn open() -> Option<Self> {
        let path = std::env::var_os("MEDIA_PLAYER_PRESENT_TRACE")?;
        let mut log = BufWriter::new(File::create(path).ok()?);
        writeln!(
            log,
            "width,height,begin_qpc,render_qpc,present_qpc,commit_qpc,copied_ui_pixels,clock_begin_qpc,clock_end_qpc,clock_timeout_ms,clock_status,clock_source,dwm_hresult,dwm_count_before,dwm_qpc_before,dwm_count_after,dwm_qpc_after"
        )
        .ok()?;
        Some(Self {
            log,
            size: (0, 0),
            remaining: 0,
            clock: None,
        })
    }

    pub(crate) fn begin(&mut self, size: (u32, u32)) -> Option<i64> {
        if self.size != size {
            self.size = size;
            self.remaining = 8;
            self.clock = None;
        }
        if self.remaining == 0 {
            return None;
        }
        self.remaining -= 1;
        Some(Self::stamp())
    }

    pub(crate) fn stamp() -> i64 {
        let mut counter = 0;
        // SAFETY: `&mut counter` is a valid stack i64 written synchronously by QPC.
        let _ = unsafe { QueryPerformanceCounter(&mut counter) };
        counter
    }

    pub(crate) fn set_clock(&mut self, size: (u32, u32), timing: ResizeClockSample) {
        if self.size == size {
            self.clock = Some(timing);
        }
    }

    pub(crate) fn record(
        &mut self,
        begin: i64,
        render: i64,
        present: i64,
        commit: i64,
        copied: u64,
    ) {
        let (width, height) = self.size;
        let clock = self.clock.take().map(|timing| timing.csv());
        let clock = clock.as_deref().unwrap_or(",,,,,,,,,");
        let _ = writeln!(
            self.log,
            "{width},{height},{begin},{render},{present},{commit},{copied},{clock}"
        );
        let _ = self.log.flush();
    }
}

// Lazily allocated ONLY when video playback actually opens and torn down
// cleanly on Stop/Home/Library/Audio (BUG-041).
struct VideoPlaneLayer {
    container: IDCompositionVisual,
    clip: IDCompositionRectangleClip,
    visual: IDCompositionVisual,
}

impl VideoPlaneLayer {
    fn new(
        device: &IDCompositionDevice,
        content_root: &IDCompositionVisual,
        matte: &IDCompositionVisual,
    ) -> Result<Self> {
        // SAFETY: `device`, `content_root`, and `matte` are live DirectComposition
        // COM objects from the same device on the UI thread; `matte` is already a
        // child of `content_root`.
        unsafe {
            let container = device.CreateVisual()?;
            let clip = device.CreateRectangleClip()?;
            container.SetClip(&clip)?;
            let visual = device.CreateVisual()?;
            container.AddVisual(&visual, true, None::<&IDCompositionVisual>)?;
            content_root.AddVisual(&container, true, matte)?;
            Ok(Self {
                container,
                clip,
                visual,
            })
        }
    }

    fn detach(self, content_root: &IDCompositionVisual) {
        // SAFETY: `self.container` is attached to `content_root` on the UI
        // thread; clearing content and detaching releases the imported DComp
        // video surface and visual tree nodes cleanly on Stop.
        unsafe {
            let _ = self.visual.SetContent(None);
            let _ = self.container.RemoveVisual(&self.visual);
            let _ = content_root.RemoveVisual(&self.container);
        }
    }
}

pub(crate) struct PlaybackLayer {
    corners: WindowCorners,
    video: Option<VideoPlaneLayer>,
    matte: IDCompositionVisual,
    active_matte: Option<(WindowMatte, IDCompositionSurface)>,
    matte_white: f32,
    current: VideoScene,
    window_size: (u32, u32),
}

fn solid_matte(
    device: &IDCompositionDevice,
    context: &ID3D11DeviceContext,
    rgb: u32,
    white: f32,
) -> Result<IDCompositionSurface> {
    // SAFETY: `device` and `context` are live DComp/D3D11 objects on the UI
    // thread. `BeginDraw` returns a writable staging texture for our 1x1 box
    // whose pitch matches 8 bytes (RGBA16F) or 4 bytes (BGRA8), and `EndDraw`
    // is invoked unconditionally before returning.
    unsafe {
        let format = if white > 0.0 {
            DXGI_FORMAT_R16G16B16A16_FLOAT
        } else {
            DXGI_FORMAT_B8G8R8A8_UNORM
        };
        let pixel = device.CreateSurface(1, 1, format, DXGI_ALPHA_MODE_IGNORE)?;
        let mut offset = POINT::default();
        let target: ID3D11Resource = pixel.BeginDraw(None, &mut offset)?;
        let bounds = D3D11_BOX {
            left: offset.x as u32,
            top: offset.y as u32,
            front: 0,
            right: offset.x as u32 + 1,
            bottom: offset.y as u32 + 1,
            back: 1,
        };
        let bgra = 0xff00_0000_u32 | rgb;
        if white > 0.0 {
            // The solid matte colors contain zero or normalized FP16 values.
            let channel = |shift: u32| {
                let c = ((rgb >> shift) & 255) as f32 / 255.0;
                let linear = if c <= 0.04045 {
                    c / 12.92
                } else {
                    ((c + 0.055) / 1.055).powf(2.4)
                };
                let bits = (linear * white).to_bits();
                if bits == 0 {
                    return 0u16;
                }
                let rounded = bits + 0xfff + ((bits >> 13) & 1);
                ((rounded >> 13) - (112 << 10)) as u16
            };
            let rgba = [channel(16), channel(8), channel(0), 0x3c00];
            context.UpdateSubresource(&target, 0, Some(&bounds), rgba.as_ptr().cast(), 8, 8);
        } else {
            context.UpdateSubresource(&target, 0, Some(&bounds), (&raw const bgra).cast(), 4, 4);
        }
        pixel.EndDraw()?;
        Ok(pixel)
    }
}

impl PlaybackLayer {
    fn set_matte(
        &mut self,
        device: &IDCompositionDevice,
        context: &ID3D11DeviceContext,
        matte: WindowMatte,
    ) -> Result<()> {
        if let Some(rgb) = matte.rgb() {
            let surface = solid_matte(device, context, rgb, self.matte_white)?;
            // SAFETY: `self.matte` and `surface` are live objects on the same
            // IDCompositionDevice manipulated on the UI thread.
            unsafe {
                self.matte.SetContent(&surface)?;
            }
            self.active_matte = Some((matte, surface));
        } else {
            // SAFETY: clearing `self.matte` content detaches any previous matte
            // surface cleanly on the UI thread.
            unsafe {
                self.matte.SetContent(None)?;
            }
            self.active_matte = None;
        }
        Ok(())
    }

    pub(crate) fn select_matte_color(
        &mut self,
        device: &IDCompositionDevice,
        context: &ID3D11DeviceContext,
        white: f32,
    ) -> Result<()> {
        self.matte_white = white;
        if let Some((kind, _)) = self.active_matte.as_ref() {
            let kind = *kind;
            self.set_matte(device, context, kind)?;
        }
        Ok(())
    }

    pub(crate) fn new(
        device: &IDCompositionDevice,
        root: &IDCompositionVisual,
        chrome: &IDCompositionVisual,
    ) -> Result<Self> {
        // The matte covers newly exposed client pixels while a resized frame
        // is being rendered, including videos with letterbox bars. Both the
        // solid matte surface and the video plane visual tree are created
        // lazily on first use (BUG-041).
        let corners = WindowCorners::new(device, root, chrome)?;
        // SAFETY: `device`, `corners.content`, and `chrome` are live
        // DirectComposition objects from the same device on the UI thread;
        // `chrome` is attached to `corners.content`.
        let matte = unsafe {
            let matte = device.CreateVisual()?;
            matte.SetTransform2(&Matrix3x2::scale(32768.0, 32768.0))?;
            corners.content.AddVisual(&matte, false, chrome)?;
            matte
        };
        Ok(Self {
            corners,
            video: None,
            matte,
            active_matte: None,
            matte_white: 0.0,
            // Start as Transparent so the first `apply` populates the single
            // active matte (or none for transparent popups).
            current: VideoScene::transparent_popup(),
            window_size: (0, 0),
        })
    }

    pub(crate) fn apply(
        &mut self,
        device: &IDCompositionDevice,
        context: &ID3D11DeviceContext,
        hwnd: HWND,
        width: u32,
        height: u32,
    ) -> Result<bool> {
        let mut scene = VIDEO_SCENES
            .with_borrow(|planes| planes.get(&(hwnd.0 as usize)).copied())
            .unwrap_or_default();
        scene.plane = scene
            .plane
            .filter(|p| p.handle != 0 && p.source_width != 0 && p.source_height != 0);
        if scene.plane.is_none() {
            scene.hdr_video = false;
        }
        let size = (width, height);
        if scene == self.current && size == self.window_size {
            return Ok(false);
        }
        self.corners.update(device, width, height, scene.corner_radius)?;
        if scene.matte != self.current.matte
            || (scene.matte.rgb().is_some() && self.active_matte.is_none())
        {
            self.set_matte(device, context, scene.matte)?;
        }
        if let Some(plane) = scene.plane {
            let created_layer = self.video.is_none();
            if self.video.is_none() {
                self.video = Some(VideoPlaneLayer::new(
                    device,
                    &self.corners.content,
                    &self.matte,
                )?);
            }
            if let Some(layer) = self.video.as_ref() {
                if created_layer
                    || scene.plane.map(|p| (p.handle, p.generation))
                        != self.current.plane.map(|p| (p.handle, p.generation))
                {
                    // SAFETY: the caller guarantees `plane.handle` is a valid
                    // DirectComposition surface handle kept alive through
                    // `CreateSurfaceFromHandle`, which duplicates ownership
                    // into the returned COM interface.
                    unsafe {
                        let surface =
                            device.CreateSurfaceFromHandle(HANDLE(plane.handle as *mut _))?;
                        layer.visual.SetContent(&surface)?;
                    }
                }
                let bounds = plane.viewport.bounds(width as f32, height as f32);
                // SAFETY: `layer.clip` and `layer.visual` are live DComp COM
                // objects owned by `self.video` on the UI thread.
                unsafe {
                    layer.clip.SetLeft2(bounds.x)?;
                    layer.clip.SetTop2(bounds.y)?;
                    layer.clip.SetRight2(bounds.x + bounds.width)?;
                    layer.clip.SetBottom2(bounds.y + bounds.height)?;
                    if let Some(picture) = plane.viewport.fit(
                        width as f32,
                        height as f32,
                        plane.source_width,
                        plane.source_height,
                    ) {
                        let scale = picture.width / plane.source_width as f32;
                        layer.visual.SetTransform2(&Matrix3x2 {
                            M11: scale,
                            M12: 0.0,
                            M21: 0.0,
                            M22: scale,
                            M31: picture.x,
                            M32: picture.y,
                        })?;
                    }
                }
            }
        } else if let Some(layer) = self.video.take() {
            // Tear down the video plane visuals and release the imported
            // surface cleanly whenever video playback stops or leaves screen.
            layer.detach(&self.corners.content);
        }
        self.current = scene;
        self.window_size = size;
        Ok(true)
    }
}

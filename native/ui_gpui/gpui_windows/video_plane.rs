// SPDX-License-Identifier: Apache-2.0
// DirectComposition playback layer for the pinned GPUI Windows renderer.
use std::{
    cell::RefCell,
    collections::HashMap,
    fs::File,
    io::{BufWriter, Write},
    sync::OnceLock,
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
        Dxgi::Common::{
            DXGI_ALPHA_MODE_IGNORE, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT,
        },
    },
    System::{
        LibraryLoader::{GetModuleHandleW, GetProcAddress},
        Performance::QueryPerformanceCounter,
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
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct VideoScene {
    pub plane: Option<VideoPlane>,
    matte: WindowMatte,
    corner_radius: f32,
}

impl VideoScene {
    pub fn playback(plane: Option<VideoPlane>) -> Self {
        Self {
            plane,
            matte: WindowMatte::Playback,
            corner_radius: 0.0,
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
        }
    }

    pub fn with_corner_radius(mut self, radius: f32) -> Self {
        self.corner_radius = radius;
        self
    }
}

thread_local! {
    static VIDEO_SCENES: RefCell<HashMap<usize, VideoScene>> = RefCell::new(HashMap::new());
}

/// Publish on the window's UI thread before the next GPUI draw. The caller keeps
/// the handle alive through import, and clears the entry when closing.
pub fn set_video_scene(hwnd: usize, scene: Option<VideoScene>) {
    VIDEO_SCENES.with_borrow_mut(|scenes| match scene {
        Some(scene) => {
            scenes.insert(hwnd, scene);
        }
        None => {
            scenes.remove(&hwnd);
        }
    });
}

type WaitForClock = unsafe extern "system" fn(u32, *const HANDLE, u32) -> u32;

// Older Windows releases still support the original DirectComposition path.
fn compositor_clock() -> Option<WaitForClock> {
    static CLOCK: OnceLock<Option<WaitForClock>> = OnceLock::new();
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
}

impl ResizeClockSample {
    pub(crate) fn wait(device: &IDCompositionDevice) -> Self {
        let begin = ResizeTrace::stamp();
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
        let status = timeout_ms
            .zip(compositor_clock())
            .map(|(timeout, wait)| unsafe { wait(0, std::ptr::null(), timeout) });
        Self {
            begin,
            end: ResizeTrace::stamp(),
            timeout_ms,
            status,
        }
    }

    fn csv(&self) -> String {
        let timeout = self.timeout_ms.map(|v| v.to_string()).unwrap_or_default();
        let status = self.status.map(|v| v.to_string()).unwrap_or_default();
        format!("{},{},{timeout},{status}", self.begin, self.end)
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
            "width,height,begin_qpc,render_qpc,present_qpc,commit_qpc,copied_ui_pixels,clock_begin_qpc,clock_end_qpc,clock_timeout_ms,clock_status"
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
        let clock = clock.as_deref().unwrap_or(",,,");
        let _ = writeln!(
            self.log,
            "{width},{height},{begin},{render},{present},{commit},{copied},{clock}"
        );
        let _ = self.log.flush();
    }
}

pub(crate) struct PlaybackLayer {
    corners: WindowCorners,
    visual: IDCompositionVisual,
    clip: IDCompositionRectangleClip,
    matte: IDCompositionVisual,
    mattes: [IDCompositionSurface; 3],
    current: VideoScene,
    window_size: (u32, u32),
}

fn solid_matte(
    device: &IDCompositionDevice,
    context: &ID3D11DeviceContext,
    rgb: u32,
    white: f32,
) -> Result<IDCompositionSurface> {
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
            // The three solid matte colors contain zero or normalized FP16 values.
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
    pub(crate) fn select_matte_color(
        &mut self,
        device: &IDCompositionDevice,
        context: &ID3D11DeviceContext,
        white: f32,
    ) -> Result<()> {
        let mattes = [
            solid_matte(device, context, 0, white)?,
            solid_matte(device, context, LIBRARY_MATTE_RGB, white)?,
            solid_matte(device, context, LIGHT_LIBRARY_MATTE_RGB, white)?,
        ];
        unsafe {
            self.matte
                .SetContent(&mattes[self.current.matte as usize])?;
        }
        self.mattes = mattes;
        Ok(())
    }

    pub(crate) fn new(
        device: &IDCompositionDevice,
        context: &ID3D11DeviceContext,
        root: &IDCompositionVisual,
        chrome: &IDCompositionVisual,
    ) -> Result<Self> {
        // The matte covers newly exposed client pixels while a resized frame
        // is being rendered, including videos with letterbox bars.
        unsafe {
            let corners = WindowCorners::new(device, root, chrome)?;
            let root = &corners.content;
            let matte = device.CreateVisual()?;
            let mattes = [
                solid_matte(device, context, 0, 0.0)?,
                solid_matte(device, context, LIBRARY_MATTE_RGB, 0.0)?,
                solid_matte(device, context, LIGHT_LIBRARY_MATTE_RGB, 0.0)?,
            ];
            matte.SetContent(&mattes[WindowMatte::Playback as usize])?;
            matte.SetTransform2(&Matrix3x2::scale(32768.0, 32768.0))?;
            let container = device.CreateVisual()?;
            let clip = device.CreateRectangleClip()?;
            container.SetClip(&clip)?;
            let visual = device.CreateVisual()?;
            container.AddVisual(&visual, true, None)?;
            root.AddVisual(&matte, false, chrome)?;
            root.AddVisual(&container, true, &matte)?;
            Ok(Self {
                corners,
                visual,
                clip,
                matte,
                mattes,
                current: VideoScene::default(),
                window_size: (0, 0),
            })
        }
    }

    pub(crate) fn apply(
        &mut self,
        device: &IDCompositionDevice,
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
        let size = (width, height);
        if scene == self.current && size == self.window_size {
            return Ok(false);
        }
        self.corners.update(width, height, scene.corner_radius)?;
        unsafe {
            if scene.matte != self.current.matte {
                self.matte.SetContent(&self.mattes[scene.matte as usize])?;
            }
            if scene.plane.map(|p| (p.handle, p.generation))
                != self.current.plane.map(|p| (p.handle, p.generation))
            {
                if let Some(plane) = scene.plane {
                    let surface = device.CreateSurfaceFromHandle(HANDLE(plane.handle as *mut _))?;
                    self.visual.SetContent(&surface)?;
                } else {
                    self.visual.SetContent(None)?;
                }
            }
            if let Some(plane) = scene.plane {
                let bounds = plane.viewport.bounds(width as f32, height as f32);
                self.clip.SetLeft2(bounds.x)?;
                self.clip.SetTop2(bounds.y)?;
                self.clip.SetRight2(bounds.x + bounds.width)?;
                self.clip.SetBottom2(bounds.y + bounds.height)?;
                if let Some(picture) = plane.viewport.fit(
                    width as f32,
                    height as f32,
                    plane.source_width,
                    plane.source_height,
                ) {
                    let scale = picture.width / plane.source_width as f32;
                    self.visual.SetTransform2(&Matrix3x2 {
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
        self.current = scene;
        self.window_size = size;
        Ok(true)
    }
}

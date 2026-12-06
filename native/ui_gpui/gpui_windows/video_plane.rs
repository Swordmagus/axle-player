// SPDX-License-Identifier: Apache-2.0
// DirectComposition playback layer for the pinned GPUI Windows renderer.
use std::{
    cell::RefCell,
    collections::HashMap,
    fs::File,
    io::{BufWriter, Write},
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
        Dxgi::Common::{DXGI_ALPHA_MODE_IGNORE, DXGI_FORMAT_B8G8R8A8_UNORM},
    },
    System::Performance::QueryPerformanceCounter,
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

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum VideoViewport {
    Window {
        title_height: f32,
        transport_height: f32,
    },
    Rect {
        x: f32,
        y: f32,
        width: f32,
        height: f32,
    },
}

#[derive(Clone, Copy)]
pub struct PictureRect {
    pub x: f32,
    pub y: f32,
    pub width: f32,
    pub height: f32,
}

impl VideoViewport {
    fn bounds(self, width: f32, height: f32) -> PictureRect {
        match self {
            Self::Window {
                title_height,
                transport_height,
            } => {
                let top = title_height.clamp(0.0, height);
                let bottom = (height - transport_height).clamp(top, height);
                PictureRect {
                    x: 0.0,
                    y: top,
                    width,
                    height: bottom - top,
                }
            }
            Self::Rect {
                x,
                y,
                width,
                height,
            } => PictureRect {
                x,
                y,
                width,
                height,
            },
        }
    }

    pub fn fit(
        self,
        width: f32,
        height: f32,
        source_width: u32,
        source_height: u32,
    ) -> Option<PictureRect> {
        let bounds = self.bounds(width, height);
        if bounds.width <= 0.0 || bounds.height <= 0.0 || source_width == 0 || source_height == 0 {
            return None;
        }
        let scale = (bounds.width / source_width as f32).min(bounds.height / source_height as f32);
        let width = source_width as f32 * scale;
        let height = source_height as f32 * scale;
        Some(PictureRect {
            x: bounds.x + (bounds.width - width) * 0.5,
            y: bounds.y + (bounds.height - height) * 0.5,
            width,
            height,
        })
    }
}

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
}

impl VideoScene {
    pub fn playback(plane: Option<VideoPlane>) -> Self {
        Self { plane, matte: WindowMatte::Playback }
    }

    pub fn library(plane: Option<VideoPlane>, light: bool) -> Self {
        Self {
            plane,
            matte: if light { WindowMatte::LightLibrary } else { WindowMatte::DarkLibrary },
        }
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

pub(crate) struct ResizeTrace {
    log: BufWriter<File>,
    size: (u32, u32),
    remaining: u8,
}

impl ResizeTrace {
    pub(crate) fn open() -> Option<Self> {
        let path = std::env::var_os("MEDIA_PLAYER_PRESENT_TRACE")?;
        let mut log = BufWriter::new(File::create(path).ok()?);
        writeln!(
            log,
            "width,height,begin_qpc,render_qpc,present_qpc,commit_qpc,copied_ui_pixels"
        )
        .ok()?;
        Some(Self {
            log,
            size: (0, 0),
            remaining: 0,
        })
    }

    pub(crate) fn begin(&mut self, size: (u32, u32)) -> Option<i64> {
        if self.size != size {
            self.size = size;
            self.remaining = 8;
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

    pub(crate) fn record(
        &mut self,
        begin: i64,
        render: i64,
        present: i64,
        commit: i64,
        copied: u64,
    ) {
        let (width, height) = self.size;
        let _ = writeln!(
            self.log,
            "{width},{height},{begin},{render},{present},{commit},{copied}"
        );
        let _ = self.log.flush();
    }
}

pub(crate) struct PlaybackLayer {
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
) -> Result<IDCompositionSurface> {
    unsafe {
        let pixel =
            device.CreateSurface(1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_IGNORE)?;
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
        context.UpdateSubresource(&target, 0, Some(&bounds), (&raw const bgra).cast(), 4, 4);
        pixel.EndDraw()?;
        Ok(pixel)
    }
}

impl PlaybackLayer {
    pub(crate) fn new(
        device: &IDCompositionDevice,
        context: &ID3D11DeviceContext,
        root: &IDCompositionVisual,
        chrome: &IDCompositionVisual,
    ) -> Result<Self> {
        // The matte covers newly exposed client pixels while a resized frame
        // is being rendered, including videos with letterbox bars.
        unsafe {
            let matte = device.CreateVisual()?;
            let mattes = [
                solid_matte(device, context, 0)?,
                solid_matte(device, context, LIBRARY_MATTE_RGB)?,
                solid_matte(device, context, LIGHT_LIBRARY_MATTE_RGB)?,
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

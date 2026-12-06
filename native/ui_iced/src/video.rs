use media_player_client::{
    Surface, TransportLayout,
    viewport::{PictureRect, VideoViewport},
};
use windows::{
    Win32::{
        Foundation::{
            DCOMPOSITION_ERROR_WINDOW_ALREADY_COMPOSED, E_INVALIDARG, HANDLE, HWND, RECT,
            RPC_E_CHANGED_MODE,
        },
        Graphics::DirectComposition::{
            DCompositionCreateDevice2, IDCompositionDevice, IDCompositionRectangleClip,
            IDCompositionTarget, IDCompositionVisual,
        },
        System::Com::{COINIT_APARTMENTTHREADED, CoInitializeEx, CoUninitialize},
        UI::{
            HiDpi::GetDpiForWindow,
            WindowsAndMessaging::{GetClientRect, IsZoomed},
        },
    },
    core::Result,
};
use windows_numerics::Matrix3x2;

pub struct Apartment(bool);

impl Apartment {
    pub fn enter() -> Result<Self> {
        let status = unsafe { CoInitializeEx(None, COINIT_APARTMENTTHREADED) };
        if status == RPC_E_CHANGED_MODE {
            return Ok(Self(false));
        }
        status.ok()?;
        Ok(Self(true))
    }
}

impl Drop for Apartment {
    fn drop(&mut self) {
        if self.0 {
            unsafe { CoUninitialize() };
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Client {
    width: i32,
    height: i32,
    dpi: u32,
    maximized: bool,
    fullscreen: bool,
}

// Refit whenever the source dimensions, handle generation, DPI or client change.
// An extent can become ready after the first poll, without a window size event.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Scene {
    client: Client,
    source: Option<Surface>,
}

impl Scene {
    fn layout(self) -> TransportLayout {
        let scale = f64::from(self.client.dpi) / 96.;
        TransportLayout::calculate(
            true,
            true,
            self.client.fullscreen,
            false,
            self.client.maximized,
            f64::from(self.client.width) / scale,
            f64::from(self.client.height) / scale,
        )
    }

    fn picture(self, layout: &TransportLayout) -> Option<(Surface, PictureRect, PictureRect)> {
        let source = self.source?;
        let scale = self.client.dpi as f32 / 96.;
        let viewport = VideoViewport::Window {
            title_height: if layout.shows(TransportLayout::TITLE) {
                (32. * scale).round()
            } else {
                0.
            },
            transport_height: (layout.footer_height as f32 * scale).round(),
        };
        let (width, height) = (self.client.width as f32, self.client.height as f32);
        let picture = viewport.fit(width, height, source.width, source.height)?;
        Some((source, viewport.bounds(width, height), picture))
    }
}

pub struct Layer {
    window: HWND,
    device: IDCompositionDevice,
    target: IDCompositionTarget,
    clip: IDCompositionRectangleClip,
    visual: IDCompositionVisual,
    committed: Option<Scene>,
    attached: Option<(usize, u64)>,
}

impl Layer {
    pub fn new(hwnd: usize) -> Result<Self> {
        let window = HWND(hwnd as *mut _);
        unsafe {
            let device: IDCompositionDevice = DCompositionCreateDevice2(None)?;
            let target = match device.CreateTargetForHwnd(window, true) {
                Err(e) if e.code() == DCOMPOSITION_ERROR_WINDOW_ALREADY_COMPOSED => {
                    device.CreateTargetForHwnd(window, false)?
                }
                result => result?,
            };
            let container = device.CreateVisual()?;
            let visual = device.CreateVisual()?;
            let clip = device.CreateRectangleClip()?;
            container.SetClip(&clip)?;
            container.AddVisual(&visual, true, None)?;
            target.SetRoot(&container)?;
            device.Commit()?;
            Ok(Self {
                window,
                device,
                target,
                clip,
                visual,
                committed: None,
                attached: None,
            })
        }
    }

    pub fn present(
        &mut self,
        fullscreen: bool,
        source: Option<Surface>,
    ) -> Result<Option<TransportLayout>> {
        let mut bounds = RECT::default();
        unsafe {
            GetClientRect(self.window, &mut bounds)?;
        }
        let dpi = unsafe { GetDpiForWindow(self.window) };
        if dpi == 0 {
            return Err(E_INVALIDARG.into());
        }
        let client = Client {
            width: bounds.right - bounds.left,
            height: bounds.bottom - bounds.top,
            dpi,
            fullscreen,
            maximized: unsafe { IsZoomed(self.window).as_bool() },
        };
        let next = Scene { client, source };
        if self.committed == Some(next) {
            return Ok(None);
        }
        let layout = next.layout();
        let plane = next.picture(&layout);
        let identity = plane.map(|(surface, _, _)| (surface.handle, surface.generation));

        // A failed setter or commit leaves the queued state uncertain. Force
        // a full rebind on the next attempt, even if the size has reverted.
        let rebind = self.committed.take().is_none() || self.attached != identity;
        unsafe {
            if rebind {
                if let Some((handle, _)) = identity {
                    let content = self
                        .device
                        .CreateSurfaceFromHandle(HANDLE(handle as *mut _))?;
                    self.visual.SetContent(&content)?;
                } else {
                    self.visual.SetContent(None)?;
                }
            }
            if let Some((source, clip, picture)) = plane {
                // The clip belongs to the unscaled parent in client pixels.
                self.clip.SetLeft2(clip.x)?;
                self.clip.SetTop2(clip.y)?;
                self.clip.SetRight2(clip.x + clip.width)?;
                self.clip.SetBottom2(clip.y + clip.height)?;
                let scale = picture.width / source.width as f32;
                self.visual.SetTransform2(&Matrix3x2 {
                    M11: scale,
                    M12: 0.,
                    M21: 0.,
                    M22: scale,
                    M31: picture.x,
                    M32: picture.y,
                })?;
            }
            self.device.Commit()?;
        }
        self.attached = identity;
        self.committed = Some(next);
        Ok(Some(layout))
    }
}

impl Drop for Layer {
    fn drop(&mut self) {
        unsafe {
            let _ = self.target.SetRoot(None);
            let _ = self.device.Commit();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn refit_when_a_delayed_surface_appears_or_changes() {
        let client = Client {
            width: 1280,
            height: 720,
            dpi: 96,
            maximized: false,
            fullscreen: false,
        };
        let pending = Scene {
            client,
            source: None,
        };
        let source = Surface {
            handle: 1,
            generation: 2,
            width: 1920,
            height: 1080,
        };
        let ready = Scene {
            client,
            source: Some(source),
        };
        let revised = Scene {
            source: Some(Surface {
                width: 1440,
                ..source
            }),
            ..ready
        };
        let hidpi = Scene {
            client: Client { dpi: 144, ..client },
            ..ready
        };
        let fullscreen = Scene {
            client: Client {
                fullscreen: true,
                ..client
            },
            ..ready
        };
        assert!(pending.picture(&pending.layout()).is_none());
        let frame = |scene: Scene| scene.picture(&scene.layout()).unwrap().2;
        assert_ne!(pending, ready);
        for scene in [revised, hidpi, fullscreen] {
            assert_ne!(ready, scene);
            assert_ne!(frame(ready), frame(scene));
        }
        let rebound = Scene {
            source: Some(Surface {
                generation: 3,
                ..source
            }),
            ..ready
        };
        assert_ne!(ready, rebound);
        assert_eq!(frame(ready), frame(rebound));
    }
}

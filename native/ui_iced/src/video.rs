use media_player_client::{
    Surface,
    viewport::{PictureRect, VideoViewport},
};
use windows::{
    Win32::{
        Foundation::{HANDLE, HWND, RPC_E_CHANGED_MODE},
        Graphics::DirectComposition::{
            DCompositionCreateDevice2, IDCompositionDevice, IDCompositionEffectGroup,
            IDCompositionTarget, IDCompositionVisual,
        },
        System::Com::{COINIT_APARTMENTTHREADED, CoInitializeEx, CoUninitialize},
        UI::WindowsAndMessaging::IsZoomed,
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

pub fn maximized(hwnd: usize) -> bool {
    unsafe { IsZoomed(HWND(hwnd as *mut _)).as_bool() }
}

// These are the physical dimensions of the UI frame being presented.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Scene {
    pub width: u32,
    pub height: u32,
    pub source: Option<Surface>,
    pub opacity: f32,
    pub caption_revision: Option<u64>,
}

impl Scene {
    // With a cue, transport brushes handle the fade. Keep the caption visible
    // on the same UI surface, with transparent pixels around it.
    fn ui_opacity(self) -> f32 {
        if self.caption_revision.is_some() {
            1.
        } else {
            self.opacity
        }
    }

    pub fn picture(self) -> Option<PictureRect> {
        let source = self.source?;
        VideoViewport::FULL_CLIENT.fit(
            self.width as f32,
            self.height as f32,
            source.width,
            source.height,
        )
    }

    fn identity(self) -> Option<(usize, u64)> {
        self.picture()?;
        let source = self.source?;
        Some((source.handle, source.generation))
    }
}

pub struct Layer {
    device: IDCompositionDevice,
    target: IDCompositionTarget,
    pub matte: IDCompositionVisual,
    video: IDCompositionVisual,
    pub controls: IDCompositionVisual,
    fade: IDCompositionEffectGroup,
    committed: Option<Scene>,
}

impl Layer {
    pub fn new(hwnd: usize) -> Result<Self> {
        unsafe {
            let device: IDCompositionDevice = DCompositionCreateDevice2(None)?;
            let target = device.CreateTargetForHwnd(HWND(hwnd as *mut _), true)?;
            let root = device.CreateVisual()?;
            let matte = device.CreateVisual()?;
            let video = device.CreateVisual()?;
            let controls = device.CreateVisual()?;
            let fade = device.CreateEffectGroup()?;
            controls.SetEffect(&fade)?;
            // As in GPUI, cover newly exposed client pixels even before the
            // first UI frame at the larger size. Only the matte is enlarged.
            matte.SetTransform2(&Matrix3x2::scale(32768., 32768.))?;
            root.AddVisual(&matte, true, None)?;
            root.AddVisual(&video, true, &matte)?;
            root.AddVisual(&controls, true, &video)?;
            target.SetRoot(&root)?;
            Ok(Self {
                device,
                target,
                matte,
                video,
                controls,
                fade,
                committed: None,
            })
        }
    }

    pub fn hidden_unchanged(&self, next: Scene) -> bool {
        next.opacity == 0. && self.committed == Some(next)
    }

    // If a setter, UI present or commit fails, the next attempt must rebind
    // everything, even if the extent or opacity has since reverted.
    pub fn stage(&mut self, next: Scene) -> Result<()> {
        let previous = self.committed.take();
        let identity = next.identity();
        unsafe {
            if previous.is_none_or(|p| p.identity() != identity) {
                if let Some((handle, _)) = identity {
                    let content = self
                        .device
                        .CreateSurfaceFromHandle(HANDLE(handle as *mut _))?;
                    self.video.SetContent(&content)?;
                } else {
                    self.video.SetContent(None)?;
                }
            }
            if previous.is_none_or(|p| {
                p.width != next.width || p.height != next.height || p.source != next.source
            }) && let (Some(rect), Some(source)) = (next.picture(), next.source)
            {
                let scale = rect.width / source.width as f32;
                self.video.SetTransform2(&Matrix3x2 {
                    M11: scale,
                    M12: 0.,
                    M21: 0.,
                    M22: scale,
                    M31: rect.x,
                    M32: rect.y,
                })?;
            }
            if previous.is_none_or(|p| p.ui_opacity() != next.ui_opacity()) {
                self.fade.SetOpacity2(next.ui_opacity())?;
            }
        }
        Ok(())
    }

    pub fn commit(&mut self, scene: Scene) -> Result<()> {
        unsafe { self.device.Commit()? };
        self.committed = Some(scene);
        Ok(())
    }
}

impl Drop for Layer {
    fn drop(&mut self) {
        unsafe {
            let _ = self.video.SetContent(None);
            let _ = self.target.SetRoot(None);
            let _ = self.device.Commit();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const SOURCE: Surface = Surface {
        handle: 1,
        generation: 2,
        width: 1920,
        height: 1080,
    };

    #[test]
    fn refit_when_a_delayed_surface_appears_or_changes() {
        let pending = Scene {
            width: 1280,
            height: 720,
            opacity: 1.,
            caption_revision: None,
            source: None,
        };
        let ready = Scene {
            source: Some(SOURCE),
            ..pending
        };
        let revised = Scene {
            source: Some(Surface {
                width: 1440,
                ..SOURCE
            }),
            ..ready
        };
        let rebound = Scene {
            source: Some(Surface {
                generation: 3,
                ..SOURCE
            }),
            ..ready
        };
        assert_eq!(pending.identity(), None);
        assert_eq!(pending.picture(), None);
        assert_ne!(ready.picture(), revised.picture());
        assert_eq!(ready.identity(), revised.identity());
        assert_ne!(ready.identity(), rebound.identity());
        assert_eq!(ready.picture(), rebound.picture());
        assert_eq!(Scene { width: 0, ..ready }.identity(), None);
    }

    #[test]
    fn visible_mid_fade_and_hidden_fit_the_same_full_client() {
        for (width, height, x, y) in [
            (1280, 720, 0., 0.),
            (1440, 900, 0., 45.),
            (1680, 720, 200., 0.),
            (480, 810, 0., 270.),
        ] {
            for opacity in [1., 0.5, 0.] {
                let scene = Scene {
                    width,
                    height,
                    opacity,
                    caption_revision: None,
                    source: Some(SOURCE),
                };
                let captioned = Scene {
                    caption_revision: Some(8),
                    ..scene
                };
                assert_eq!(scene.ui_opacity(), opacity);
                assert_eq!(captioned.ui_opacity(), 1.);
                assert_eq!(captioned.picture(), scene.picture());
                assert_ne!(captioned, scene);
                assert_ne!(
                    captioned,
                    Scene {
                        caption_revision: Some(9),
                        ..scene
                    }
                );
                assert_eq!(
                    scene.picture().unwrap(),
                    PictureRect {
                        x,
                        y,
                        width: width as f32 - x * 2.,
                        height: height as f32 - y * 2.,
                    }
                );
            }
        }
    }
}

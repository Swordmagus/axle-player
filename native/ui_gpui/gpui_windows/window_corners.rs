// SPDX-License-Identifier: Apache-2.0
use std::f64::consts::FRAC_PI_2;

use anyhow::Result;
use windows::Win32::Graphics::DirectComposition::{
    DCOMPOSITION_BORDER_MODE_SOFT, IDCompositionDevice, IDCompositionRectangleClip,
    IDCompositionVisual,
};
use windows_numerics::Matrix3x2;

// The unit corner is x^4 + y^4 = 1. At a straight edge the offset from
// the tangent starts in degree four, giving zero curvature and zero
// curvature derivative at the junction. DirectComposition accepts convex
// rectangular clips. Intersect the tangent half-planes to tessellate this
// contour without reading the movie or rasterizing a new window image.
const QUADRANT_STEPS: usize = 16;

struct TangentClip {
    bounds: IDCompositionRectangleClip,
    cosine: f64,
    sine: f64,
    support: f64,
    coverage_offset: f64,
}

// Lazily allocated only while a window has non-zero rounded corners; detached
// and dropped on fullscreen, maximized, or unrounded popup windows (BUG-041).
struct RoundedChain {
    entrance: IDCompositionVisual,
    extent: IDCompositionRectangleClip,
    unrotate: IDCompositionVisual,
    clips: Vec<TangentClip>,
}

impl RoundedChain {
    fn new(device: &IDCompositionDevice) -> Result<Self> {
        // SAFETY: `device` is a valid live IDCompositionDevice owned by
        // DirectComposition on the UI thread; every returned COM object is
        // reference-counted and checked via `?`.
        unsafe {
            let entrance = device.CreateVisual()?;
            let extent = device.CreateRectangleClip()?;
            entrance.SetClip(&extent)?;
            let step = FRAC_PI_2 / QUADRANT_STEPS as f64;
            let mut parent = entrance.clone();
            let mut clips = Vec::with_capacity(QUADRANT_STEPS - 1);
            for i in 1..QUADRANT_STEPS {
                let (sine, cosine) = (step * i as f64).sin_cos();
                let support = (cosine.powf(4.0 / 3.0) + sine.powf(4.0 / 3.0)).powf(0.75);
                let visual = device.CreateVisual()?;
                visual.SetTransform2(&rotation(step))?;
                visual.SetBorderMode(DCOMPOSITION_BORDER_MODE_SOFT)?;
                let bounds = device.CreateRectangleClip()?;
                visual.SetClip(&bounds)?;
                parent.AddVisual(&visual, true, None::<&IDCompositionVisual>)?;
                parent = visual.clone();
                clips.push(TangentClip {
                    bounds,
                    cosine,
                    sine,
                    support,
                    // Windows' soft clip overfills the two almost-axis-aligned
                    // planes and underfills the steeper ones. Correct the
                    // measured coverage in native pixels, independent of DPI.
                    coverage_offset: if i == 1 || i == QUADRANT_STEPS - 1 {
                        0.055
                    } else {
                        -0.030
                    },
                });
            }
            // The leaf cancels the clip-space rotations. All picture and
            // UI coordinates stay in the original physical client space.
            let unrotate = device.CreateVisual()?;
            unrotate.SetTransform2(&rotation(-step * (QUADRANT_STEPS - 1) as f64))?;
            parent.AddVisual(&unrotate, true, None::<&IDCompositionVisual>)?;
            Ok(Self {
                entrance,
                extent,
                unrotate,
                clips,
            })
        }
    }

    fn apply_bounds(&self, width: u32, height: u32, radius: f32) -> Result<()> {
        let x = width as f64 * 0.5;
        let y = height as f64 * 0.5;
        // Soft DirectComposition clips cover fractional boundary samples
        // outside the mathematical edge. Compensate in device pixels
        // after DPI scaling so the visible curve has the requested radius.
        let r = (f64::from(radius) + 1.25).min(x).min(y);
        // SAFETY: `extent` and every `clip.bounds` are live DirectComposition
        // rectangle clip objects owned by `self` on the UI thread.
        unsafe {
            self.extent.SetRight2(width as f32)?;
            self.extent.SetBottom2(height as f32)?;
            for clip in &self.clips {
                let (c, s) = (clip.cosine, clip.sine);
                let (cx, cy) = (c * x + s * y, -s * x + c * y);
                let half_w = c * (x - r) + s * (y - r) + r * clip.support - clip.coverage_offset;
                let half_h = s * (x - r) + c * (y - r) + r * clip.support - clip.coverage_offset;
                clip.bounds.SetLeft2((cx - half_w) as f32)?;
                clip.bounds.SetTop2((cy - half_h) as f32)?;
                clip.bounds.SetRight2((cx + half_w) as f32)?;
                clip.bounds.SetBottom2((cy + half_h) as f32)?;
            }
        }
        Ok(())
    }
}

pub(super) struct WindowCorners {
    root: IDCompositionVisual,
    pub(super) content: IDCompositionVisual,
    chain: Option<RoundedChain>,
    geometry: (u32, u32, f32),
}

fn rotation(angle: f64) -> Matrix3x2 {
    let (sine, cosine) = angle.sin_cos();
    Matrix3x2 {
        M11: cosine as f32,
        M12: sine as f32,
        M21: -sine as f32,
        M22: cosine as f32,
        M31: 0.0,
        M32: 0.0,
    }
}

impl WindowCorners {
    pub(super) fn new(
        device: &IDCompositionDevice,
        root: &IDCompositionVisual,
        chrome: &IDCompositionVisual,
    ) -> Result<Self> {
        // SAFETY: `device`, `root`, and `chrome` are live DirectComposition COM
        // interfaces created on the same device and manipulated on the UI thread;
        // `chrome` was just attached directly to `root` by DirectComposition::new.
        unsafe {
            let content = device.CreateVisual()?;
            root.RemoveVisual(chrome)?;
            content.AddVisual(chrome, true, None::<&IDCompositionVisual>)?;
            root.AddVisual(&content, true, None::<&IDCompositionVisual>)?;
            Ok(Self {
                root: root.clone(),
                content,
                chain: None,
                geometry: (0, 0, 0.0),
            })
        }
    }

    pub(super) fn update(
        &mut self,
        device: &IDCompositionDevice,
        width: u32,
        height: u32,
        radius: f32,
    ) -> Result<()> {
        if self.geometry == (width, height, radius) {
            return Ok(());
        }
        let rounded = radius > 0.0 && width > 0 && height > 0;
        if rounded {
            let newly_created = self.chain.is_none();
            if self.chain.is_none() {
                self.chain = Some(RoundedChain::new(device)?);
            }
            if let Some(chain) = self.chain.as_ref() {
                chain.apply_bounds(width, height, radius)?;
                if newly_created {
                    // SAFETY: `content` is currently a direct child of `root`
                    // (since `chain` was `None`), and `chain` belongs to the
                    // same DirectComposition device on the UI thread.
                    unsafe {
                        self.root.RemoveVisual(&self.content)?;
                        chain
                            .unrotate
                            .AddVisual(&self.content, true, None::<&IDCompositionVisual>)?;
                        self.root
                            .AddVisual(&chain.entrance, true, None::<&IDCompositionVisual>)?;
                    }
                }
            }
        } else if let Some(chain) = self.chain.take() {
            // SAFETY: `chain.entrance` is attached to `root` and `content` is
            // attached to `chain.unrotate`; detaching both before dropping
            // `chain` restores `content` directly under `root` and releases all
            // 17 rounded-clip visuals and 16 clip objects.
            unsafe {
                self.root.RemoveVisual(&chain.entrance)?;
                chain.unrotate.RemoveVisual(&self.content)?;
                self.root
                    .AddVisual(&self.content, true, None::<&IDCompositionVisual>)?;
            }
        }
        self.geometry = (width, height, radius);
        Ok(())
    }
}

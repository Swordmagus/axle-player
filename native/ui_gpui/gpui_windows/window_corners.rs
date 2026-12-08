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

pub(super) struct WindowCorners {
    root: IDCompositionVisual,
    pub(super) content: IDCompositionVisual,
    entrance: IDCompositionVisual,
    extent: IDCompositionRectangleClip,
    unrotate: IDCompositionVisual,
    clips: Vec<TangentClip>,
    rounded: bool,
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
        unsafe {
            let content = device.CreateVisual()?;
            root.RemoveVisual(chrome)?;
            content.AddVisual(chrome, true, None::<&IDCompositionVisual>)?;
            root.AddVisual(&content, true, None::<&IDCompositionVisual>)?;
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
                root: root.clone(),
                content,
                entrance,
                extent,
                unrotate,
                clips,
                rounded: false,
                geometry: (0, 0, 0.0),
            })
        }
    }

    pub(super) fn update(&mut self, width: u32, height: u32, radius: f32) -> Result<()> {
        if self.geometry == (width, height, radius) {
            return Ok(());
        }
        let rounded = radius > 0.0 && width > 0 && height > 0;
        unsafe {
            if rounded {
                let x = width as f64 * 0.5;
                let y = height as f64 * 0.5;
                // Soft DirectComposition clips cover fractional boundary samples
                // outside the mathematical edge. Compensate in device pixels
                // after DPI scaling so the visible curve has the requested radius.
                let r = (f64::from(radius) + 1.25).min(x).min(y);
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
            if rounded != self.rounded {
                if rounded {
                    self.root.RemoveVisual(&self.content)?;
                    self.unrotate
                        .AddVisual(&self.content, true, None::<&IDCompositionVisual>)?;
                    self.root
                        .AddVisual(&self.entrance, true, None::<&IDCompositionVisual>)?;
                } else {
                    self.root.RemoveVisual(&self.entrance)?;
                    self.unrotate.RemoveVisual(&self.content)?;
                    self.root
                        .AddVisual(&self.content, true, None::<&IDCompositionVisual>)?;
                }
                self.rounded = rounded;
            }
        }
        self.geometry = (width, height, radius);
        Ok(())
    }
}

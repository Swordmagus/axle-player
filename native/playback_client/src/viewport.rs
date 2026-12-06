// SPDX-License-Identifier: Apache-2.0
//! Physical-pixel geometry shared by the playback renderers and subtitle placement.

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

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PictureRect {
    pub x: f32,
    pub y: f32,
    pub width: f32,
    pub height: f32,
}

impl VideoViewport {
    pub const FULL_CLIENT: Self = Self::Window {
        title_height: 0.0,
        transport_height: 0.0,
    };

    pub fn bounds(self, width: f32, height: f32) -> PictureRect {
        match self {
            Self::Window {
                title_height,
                transport_height,
            } => {
                if !height.is_finite()
                    || height <= 0.0
                    || !title_height.is_finite()
                    || !transport_height.is_finite()
                {
                    return PictureRect {
                        x: 0.,
                        y: 0.,
                        width: 0.,
                        height: 0.,
                    };
                }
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
        if !width.is_finite() || !height.is_finite() || width <= 0.0 || height <= 0.0 {
            return None;
        }
        let bounds = self.bounds(width, height);
        if ![bounds.x, bounds.y, bounds.width, bounds.height]
            .into_iter()
            .all(f32::is_finite)
        {
            return None;
        }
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

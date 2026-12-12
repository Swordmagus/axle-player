// Keep the UI toolkit's image and text types out of the shared bridge client.
use gpui::RenderImage;
pub use media_player_client::*;
use std::{path::Path, sync::Arc};

pub struct CaptionRegion {
    pub x: u32,
    pub y: u32,
    pub width: u32,
    pub height: u32,
    pub image: Arc<RenderImage>,
}

pub struct CaptionPicture {
    pub serial: u64,
    pub width: u32,
    pub height: u32,
    pub regions: Vec<CaptionRegion>,
}

fn render_image(region: BitmapRegion) -> Option<Arc<RenderImage>> {
    // GPUI's Windows image atlas consumes BGRA. Pass the native bytes through.
    let pixels = image::RgbaImage::from_raw(region.width, region.height, region.bgra)?;
    Some(Arc::new(RenderImage::new(vec![image::Frame::new(pixels)])))
}

impl CaptionPicture {
    pub fn from_native(picture: BitmapSubtitle) -> Self {
        let regions = picture
            .regions
            .into_iter()
            .filter_map(|region| {
                Some(CaptionRegion {
                    x: region.x,
                    y: region.y,
                    width: region.width,
                    height: region.height,
                    image: render_image(region)?,
                })
            })
            .collect();
        Self {
            serial: picture.serial,
            width: picture.width,
            height: picture.height,
            regions,
        }
    }
}

pub fn thumbnail(path: &Path) -> Option<(Arc<RenderImage>, usize)> {
    let mut region = Player::thumbnail(path)?;
    // Some shell handlers return a larger cached image than requested.
    if region.width > 224 || region.height > 224 {
        let pixels = image::RgbaImage::from_raw(region.width, region.height, region.bgra)?;
        let scale = 224.0 / region.width.max(region.height) as f64;
        region.width = ((region.width as f64 * scale).round() as u32).max(1);
        region.height = ((region.height as f64 * scale).round() as u32).max(1);
        region.bgra = image::imageops::thumbnail(&pixels, region.width, region.height).into_raw();
    }
    let bytes = region.bgra.len();
    render_image(region).map(|image| (image, bytes))
}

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

pub fn thumbnail(path: &Path) -> Option<Arc<RenderImage>> {
    render_image(Player::thumbnail(path)?)
}

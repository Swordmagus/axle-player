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

/// Owns the one picture displayed by this player. An empty update clears
/// the cue. No update leaves the existing serial and GPU images intact.
#[derive(Default)]
pub struct CaptionSlot(Option<CaptionPicture>);

impl CaptionSlot {
    pub fn as_ref(&self) -> Option<&CaptionPicture> {
        self.0.as_ref()
    }

    pub fn set(&mut self, next: Option<BitmapSubtitle>, cx: &mut gpui::App) {
        self.replace(next, |old| {
            // GPUI removes the current window from App.windows while updating
            // it. Retire its atlas entries after it has been put back. Each
            // region owns a fresh RenderImage, never shared with a later cue.
            cx.defer(move |cx| {
                for region in old.regions {
                    cx.drop_image(region.image, None);
                }
            });
        });
    }

    fn replace(&mut self, next: Option<BitmapSubtitle>, retire: impl FnOnce(CaptionPicture)) {
        let picture = next.map(CaptionPicture::from_native);
        if let Some(old) = std::mem::replace(&mut self.0, picture) {
            retire(old);
        }
    }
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

#[cfg(test)]
mod tests {
    use super::*;

    fn cue(serial: u64) -> BitmapSubtitle {
        BitmapSubtitle {
            serial,
            width: 2,
            height: 1,
            regions: (0..2)
                .map(|x| BitmapRegion {
                    x,
                    y: 0,
                    width: 1,
                    height: 1,
                    bgra: vec![0, 127, 255, 255],
                })
                .collect(),
        }
    }

    #[test]
    fn repeated_caption_replacement_retires_only_the_outgoing_images() {
        let mut slot = CaptionSlot::default();
        slot.replace(Some(cue(1)), |_| panic!("nothing to retire"));
        for serial in 2..=512 {
            let current = slot.as_ref().unwrap();
            let first = Arc::downgrade(&current.regions[0].image);
            let last = Arc::downgrade(&current.regions[1].image);
            let mut retired = None;
            slot.replace(Some(cue(serial)), |old| retired = Some(old));
            let old = retired.unwrap();
            assert_eq!(old.serial, serial - 1);
            assert_eq!(old.regions.len(), 2);
            assert_eq!(slot.as_ref().unwrap().serial, serial);
            assert!(first.upgrade().is_some() && last.upgrade().is_some());
            drop(old);
            assert!(first.upgrade().is_none() && last.upgrade().is_none());
        }
    }

    #[test]
    fn clearing_twice_and_reusing_a_serial_does_not_retire_the_new_picture() {
        let mut slot = CaptionSlot::default();
        slot.replace(Some(cue(9)), |_| panic!("empty slot"));
        let mut outgoing = None;
        slot.replace(None, |old| outgoing = Some(old));
        assert!(slot.as_ref().is_none());
        slot.replace(None, |_| panic!("duplicate retirement"));
        slot.replace(Some(cue(9)), |_| panic!("old session was cleared"));
        let old = outgoing.unwrap();
        let current = slot.as_ref().unwrap();
        assert!(!Arc::ptr_eq(&old.regions[0].image, &current.regions[0].image));
        drop(old);
        assert_eq!(slot.as_ref().unwrap().regions.len(), 2);
    }
}

use media_player_client::viewport::VideoViewport;

#[derive(Default)]
pub struct Caption {
    text: String,
    revision: u64,
}

impl Caption {
    pub fn update(&mut self, mut text: String) {
        if text.trim().is_empty() {
            text.clear();
        }
        if text != self.text {
            self.text = text;
            self.revision = self.revision.wrapping_add(1);
        }
    }

    pub fn text(&self) -> &str {
        &self.text
    }

    /// Only a revision number goes to the compositor and the trace.
    pub fn revision(&self) -> Option<u64> {
        (!self.text.is_empty()).then_some(self.revision)
    }
}

// Match GPUI's default text placement in logical pixels. Fit is proportional
// at any scale. Keep the same clearance when the transport slides out.
pub struct Placement {
    pub side: f32,
    pub bottom: f32,
    pub font_size: f32,
}

impl Placement {
    pub fn new(width: f32, height: f32, source: (u32, u32), footer: f32) -> Self {
        let (side, below) = VideoViewport::FULL_CLIENT
            .fit(width, height, source.0, source.1)
            .map_or((width * 0.1, 0.), |p| (p.x + p.width * 0.1, p.y));
        Self {
            side,
            bottom: below.max(footer) + 18.,
            font_size: (height * 0.034).clamp(16., 46.),
        }
    }
}

#[test]
fn unchanged_text_keeps_its_revision_and_blank_cues_clear() {
    let mut cue = Caption::default();
    assert_eq!(cue.revision(), None);
    cue.update("First\n二".into());
    assert_eq!(cue.text(), "First\n二");
    let first = cue.revision().unwrap();
    cue.update("First\n二".into());
    assert_eq!(cue.revision(), Some(first));
    cue.update("Next".into());
    assert_ne!(cue.revision().unwrap(), first);
    cue.update(" \n".into());
    assert_eq!(cue.revision(), None);
    cue.update("First\n二".into());
    assert_ne!(cue.revision().unwrap(), first);
}

#[test]
fn captions_clear_the_footer_and_stay_inside_the_fitted_picture() {
    let source = (1920, 1080);
    let tall = Placement::new(480., 810., source, 117.);
    assert_eq!((tall.side, tall.bottom), (48., 288.));
    let wide = Placement::new(1680., 720., source, 117.);
    assert_eq!((wide.side, wide.bottom), (328., 135.));
    let full = Placement::new(3840., 2160., source, 149.);
    assert_eq!((full.bottom, full.font_size), (167., 46.));
    assert_eq!(Placement::new(420., 320., source, 98.).font_size, 16.);
}

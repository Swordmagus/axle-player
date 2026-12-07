//! Keep Iced's normal application, event loop, widgets and glyph renderer.
//! Its renderer selects the window compositor through an associated type.
use crate::{Message, Session, compositor::Compositor};
use iced_wgpu::{
    Renderer as Wgpu,
    core::{
        Background, Color, Font, Layout, Length, Pixels, Point, Rectangle, Size, Theme,
        Transformation, Widget, image, layout, mouse, renderer, text, widget::Tree,
    },
    graphics::compositor,
};
use media_player_client::{ChromeFrame, Surface};
use std::rc::Rc;

pub struct Renderer {
    pub ui: Wgpu,
    pub frame: Frame,
}

impl Renderer {
    pub fn wrap(ui: Wgpu) -> Self {
        Self {
            ui,
            frame: Frame::default(),
        }
    }
}

impl compositor::Default for Renderer {
    type Compositor = Compositor;
}

// A passive widget passes the video and fade for this exact widget tree to
// present(). No global HWND slot, second event loop or video pixel copy.
#[derive(Clone, Default)]
pub struct Frame {
    pub session: Option<Rc<Session>>,
    pub source: Option<Surface>,
    pub chrome: ChromeFrame,
    pub caption_revision: Option<u64>,
    pub playing: bool,
    pub position: f64,
    pub volume: i32,
    pub muted: bool,
}

impl Widget<Message, Theme, Renderer> for Frame {
    fn size(&self) -> Size<Length> {
        Size::new(Length::Fill, Length::Fill)
    }

    fn layout(&mut self, _: &mut Tree, _: &Renderer, limits: &layout::Limits) -> layout::Node {
        layout::Node::new(limits.max())
    }

    fn draw(
        &self,
        _: &Tree,
        renderer: &mut Renderer,
        _: &Theme,
        _: &renderer::Style,
        _: Layout<'_>,
        _: mouse::Cursor,
        _: &Rectangle,
    ) {
        renderer.frame = self.clone();
    }
}

impl renderer::Renderer for Renderer {
    fn start_layer(&mut self, bounds: Rectangle) {
        self.ui.start_layer(bounds);
    }
    fn end_layer(&mut self) {
        self.ui.end_layer();
    }
    fn start_transformation(&mut self, transform: Transformation) {
        self.ui.start_transformation(transform);
    }
    fn end_transformation(&mut self) {
        self.ui.end_transformation();
    }
    fn fill_quad(&mut self, quad: renderer::Quad, background: impl Into<Background>) {
        self.ui.fill_quad(quad, background);
    }
    fn reset(&mut self, bounds: Rectangle) {
        self.frame = Frame::default();
        self.ui.reset(bounds);
    }
    fn allocate_image(
        &mut self,
        handle: &image::Handle,
        callback: impl FnOnce(Result<image::Allocation, image::Error>) + Send + 'static,
    ) {
        self.ui.allocate_image(handle, callback);
    }
}

impl text::Renderer for Renderer {
    type Font = Font;
    type Paragraph = <Wgpu as text::Renderer>::Paragraph;
    type Editor = <Wgpu as text::Renderer>::Editor;
    const ICON_FONT: Font = Wgpu::ICON_FONT;
    const CHECKMARK_ICON: char = Wgpu::CHECKMARK_ICON;
    const ARROW_DOWN_ICON: char = Wgpu::ARROW_DOWN_ICON;
    const SCROLL_UP_ICON: char = Wgpu::SCROLL_UP_ICON;
    const SCROLL_DOWN_ICON: char = Wgpu::SCROLL_DOWN_ICON;
    const SCROLL_LEFT_ICON: char = Wgpu::SCROLL_LEFT_ICON;
    const SCROLL_RIGHT_ICON: char = Wgpu::SCROLL_RIGHT_ICON;
    const ICED_LOGO: char = Wgpu::ICED_LOGO;

    fn default_font(&self) -> Font {
        self.ui.default_font()
    }
    fn default_size(&self) -> Pixels {
        self.ui.default_size()
    }
    fn fill_paragraph(
        &mut self,
        text: &Self::Paragraph,
        at: Point,
        color: Color,
        bounds: Rectangle,
    ) {
        self.ui.fill_paragraph(text, at, color, bounds);
    }
    fn fill_editor(&mut self, editor: &Self::Editor, at: Point, color: Color, bounds: Rectangle) {
        self.ui.fill_editor(editor, at, color, bounds);
    }
    fn fill_text(
        &mut self,
        text: text::Text<String, Font>,
        at: Point,
        color: Color,
        bounds: Rectangle,
    ) {
        self.ui.fill_text(text, at, color, bounds);
    }
}

impl renderer::Headless for Renderer {
    async fn new(font: Font, size: Pixels, backend: Option<&str>) -> Option<Self> {
        <Wgpu as renderer::Headless>::new(font, size, backend)
            .await
            .map(Self::wrap)
    }
    fn name(&self) -> String {
        self.ui.name()
    }
    fn screenshot(&mut self, size: Size<u32>, scale: f32, color: Color) -> Vec<u8> {
        renderer::Headless::screenshot(&mut self.ui, size, scale, color)
    }
}

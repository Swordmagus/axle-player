//! The timeline uses the GPUI rail endpoints for both drawing and hit tests.
//! Dragging changes the clock and thumb locally. Release seeks exactly once.
use crate::{Message, renderer::Renderer, transport::ACCENT};
use iced_wgpu::core::{
    Clipboard, Color, Event, Layout, Length, Point, Rectangle, Shell, Size, Theme, Widget, border,
    keyboard, layout, mouse,
    renderer::{self, Renderer as _},
    touch,
    widget::{Tree, tree},
    window,
};

pub struct Rail {
    pub position: f64,
    pub duration: f64,
    pub enabled: bool,
    pub generation: u64,
    pub alpha: f32,
}

#[derive(Default)]
struct Input {
    // None denotes the mouse, otherwise track the initiating finger.
    drag: Option<(Option<touch::Finger>, u64, f64)>,
    control: bool,
}

impl Rail {
    fn input(
        &self,
        input: &mut Input,
        event: &Event,
        bounds: Rectangle,
        cursor: mouse::Cursor,
    ) -> Option<Message> {
        use keyboard::{Key, key::Named};
        use mouse::{Button::Left, Event as Mouse};
        use touch::Event as Touch;
        if let Event::Keyboard(keyboard::Event::ModifiersChanged(modifiers)) = event {
            input.control = modifiers.control();
        }
        let cancel = !self.enabled
            || bounds.width <= 0.
            || matches!(
                event,
                Event::Window(window::Event::Unfocused)
                    | Event::Keyboard(keyboard::Event::KeyPressed {
                        key: Key::Named(Named::F11 | Named::Escape),
                        ..
                    })
            )
            || input.drag.is_some_and(|(_, g, _)| g != self.generation);
        if cancel {
            return input.drag.take().map(|_| Message::Preview(None));
        }
        let (contact, at) = match *event {
            Event::Touch(
                Touch::FingerPressed { id, position }
                | Touch::FingerMoved { id, position }
                | Touch::FingerLifted { id, position }
                | Touch::FingerLost { id, position },
            ) => (Some(id), Some(position)),
            _ => (None, cursor.land().position()),
        };
        let value = |position: Point| {
            self.duration * f64::from(((position.x - bounds.x) / bounds.width).clamp(0., 1.))
        };
        if let Some((id, generation, preview)) = input.drag {
            if contact != id {
                return None;
            }
            match *event {
                Event::Mouse(Mouse::CursorMoved { .. })
                | Event::Touch(Touch::FingerMoved { .. }) => {
                    let next = value(at?);
                    input.drag = Some((id, generation, next));
                    Some(Message::Preview(Some(next)))
                }
                Event::Mouse(Mouse::ButtonReleased(Left))
                | Event::Touch(Touch::FingerLifted { .. }) => {
                    input.drag = None;
                    Some(Message::Seek(generation, at.map_or(preview, value)))
                }
                Event::Touch(Touch::FingerLost { .. }) => {
                    input.drag = None;
                    Some(Message::Preview(None))
                }
                _ => None,
            }
        } else {
            let at = if contact.is_some() {
                at?
            } else {
                cursor.position()?
            };
            if !bounds.contains(at) {
                return None;
            }
            let step = match event {
                Event::Mouse(Mouse::ButtonPressed(Left))
                | Event::Touch(Touch::FingerPressed { .. }) => {
                    let preview = value(at);
                    input.drag = Some((contact, self.generation, preview));
                    return Some(Message::Preview(Some(preview)));
                }
                Event::Keyboard(keyboard::Event::KeyPressed {
                    key: Key::Named(Named::ArrowUp),
                    ..
                }) => 0.1,
                Event::Keyboard(keyboard::Event::KeyPressed {
                    key: Key::Named(Named::ArrowDown),
                    ..
                }) => -0.1,
                Event::Mouse(Mouse::WheelScrolled { delta }) if input.control => {
                    let (mouse::ScrollDelta::Lines { y, .. }
                    | mouse::ScrollDelta::Pixels { y, .. }) = delta;
                    0.1 * f64::from(y.signum())
                }
                _ => return None,
            };
            Some(Message::Seek(
                self.generation,
                (self.position + step).clamp(0., self.duration),
            ))
        }
    }
}

impl Widget<Message, Theme, Renderer> for Rail {
    fn tag(&self) -> tree::Tag {
        tree::Tag::of::<Input>()
    }
    fn state(&self) -> tree::State {
        tree::State::new(Input::default())
    }
    fn size(&self) -> Size<Length> {
        Size::new(Length::Fill, Length::Fixed(34.))
    }
    fn layout(&mut self, _: &mut Tree, _: &Renderer, limits: &layout::Limits) -> layout::Node {
        layout::Node::new(limits.resolve(Length::Fill, 34., Size::ZERO))
    }

    fn update(
        &mut self,
        tree: &mut Tree,
        event: &Event,
        layout: Layout<'_>,
        cursor: mouse::Cursor,
        _: &Renderer,
        _: &mut dyn Clipboard,
        shell: &mut Shell<'_, Message>,
        _: &Rectangle,
    ) {
        if let Some(action) = self.input(tree.state.downcast_mut(), event, layout.bounds(), cursor)
        {
            shell.publish(action);
            shell.capture_event();
        }
    }

    fn mouse_interaction(
        &self,
        tree: &Tree,
        layout: Layout<'_>,
        cursor: mouse::Cursor,
        _: &Rectangle,
        _: &Renderer,
    ) -> mouse::Interaction {
        if self.enabled
            && (tree.state.downcast_ref::<Input>().drag.is_some()
                || cursor.is_over(layout.bounds()))
        {
            mouse::Interaction::Pointer
        } else {
            mouse::Interaction::None
        }
    }

    fn draw(
        &self,
        _: &Tree,
        ui: &mut Renderer,
        _: &Theme,
        _: &renderer::Style,
        layout: Layout<'_>,
        _: mouse::Cursor,
        _: &Rectangle,
    ) {
        let bounds = layout.bounds();
        let width = bounds.width;
        let amount = if self.duration > 0. {
            width * (self.position / self.duration) as f32
        } else {
            0.
        };
        let mut fill = |x: f32, y: f32, w: f32, h: f32, color: Color| {
            ui.fill_quad(
                renderer::Quad {
                    bounds: Rectangle::new(Point::new(bounds.x + x, bounds.y + y), Size::new(w, h)),
                    border: border::rounded(h / 2.),
                    ..Default::default()
                },
                color.scale_alpha(self.alpha),
            );
        };
        fill(0., 14., width, 4., Color::from_rgb8(152, 152, 152));
        fill(0., 14., amount, 4., ACCENT);
        let left = (amount - 10.).clamp(-4., (width - 16.).max(-4.));
        fill(left, 6., 20., 20., Color::from_rgb8(72, 72, 72));
        fill(left + 5., 11., 10., 10., ACCENT);
    }
}

#[test]
fn release_outside_commits_once_and_replacement_cancels() {
    let press = Event::Mouse(mouse::Event::ButtonPressed(mouse::Button::Left));
    let release = Event::Mouse(mouse::Event::ButtonReleased(mouse::Button::Left));
    let bounds = Rectangle::new(Point::new(100., 10.), Size::new(400., 34.));
    let inside = mouse::Cursor::Available(Point::new(300., 22.));
    let outside = mouse::Cursor::Available(Point::new(800., 10.));
    let mut rail = Rail {
        position: 2.,
        duration: 60.,
        enabled: true,
        generation: 17,
        alpha: 1.,
    };
    let mut input = Input::default();
    assert_eq!(
        rail.input(&mut input, &press, bounds, inside),
        Some(Message::Preview(Some(30.)))
    );
    assert_eq!(
        rail.input(&mut input, &release, bounds, outside),
        Some(Message::Seek(17, 60.))
    );
    assert_eq!(rail.input(&mut input, &release, bounds, inside), None);
    rail.input(&mut input, &press, bounds, inside);
    rail.generation = 18;
    assert_eq!(
        rail.input(&mut input, &release, bounds, inside),
        Some(Message::Preview(None))
    );
    rail.enabled = false;
    assert_eq!(rail.input(&mut input, &press, bounds, inside), None);
}

use crate::{Element, Message, Probe, caption::Placement, rail::Rail};
use iced::{
    Color, Fill, Font, Point, Size, Theme, Vector, border, gradient,
    widget::{Space, button, column, container, float, row, slider, text},
};
use media_player_client::{RingPalette, TransportLayout};
use std::sync::OnceLock;

const ICON: Font = Font::with_name("Media Player Fluent Icons");
const PANEL: Color = Color::from_rgb8(21, 21, 21);
// Dark playback surface from ui_winui/reference_transport_values.h.
const OVERLAY: Color = Color::from_rgba8(28, 28, 28, 179. / 255.);
pub const ACCENT: Color = Color::from_rgb8(237, 117, 37);
const TITLE: f32 = 32.;

pub fn contains(layout: &TransportLayout, size: Size, at: Point) -> bool {
    at.x >= 0.
        && at.x < size.width
        && at.y >= 0.
        && at.y <= size.height
        && ((at.y < TITLE && layout.shows(TransportLayout::TITLE))
            || at.y >= size.height - layout.footer_height as f32)
}

fn offsets(layout: &TransportLayout, opacity: f32) -> (f32, f32) {
    let hidden = 1. - opacity;
    (
        -TITLE * hidden,
        104_f32.min(layout.footer_height as f32) * hidden,
    )
}

fn clock(value: f64) -> String {
    let total = value.max(0.) as u64;
    format!("{}:{:02}:{:02}", total / 3600, total / 60 % 60, total % 60)
}

fn play_style(status: button::Status, alpha: f32) -> button::Style {
    static RINGS: OnceLock<[RingPalette; 3]> = OnceLock::new();
    let state = match status {
        button::Status::Hovered => 1,
        button::Status::Pressed => 2,
        _ => 0,
    };
    let palette = &RINGS.get_or_init(|| std::array::from_fn(RingPalette::reference))[state];
    let angle = std::f32::consts::FRAC_PI_2 + (palette.end_y - palette.start_y).atan();
    let mut gradient = gradient::Linear::new(angle);
    for index in 0..palette.count as usize {
        let argb = palette.colors[index];
        let rgb = Color::from_rgb8((argb >> 16) as u8, (argb >> 8) as u8, argb as u8);
        gradient = gradient.add_stop(palette.offsets[index], rgb.scale_alpha(alpha));
    }
    button::Style {
        background: Some(iced::Gradient::from(gradient).into()),
        border: border::rounded(50),
        text_color: Color::WHITE.scale_alpha(alpha),
        ..Default::default()
    }
}

fn slider_style(theme: &Theme, status: slider::Status, alpha: f32) -> slider::Style {
    let mut style = slider::default(theme, status).with_circular_handle(6.);
    style.rail.width = 4.;
    let accent = ACCENT.scale_alpha(alpha);
    style.rail.backgrounds = (
        accent.into(),
        Color::from_rgb8(152, 152, 152).scale_alpha(alpha).into(),
    );
    style.rail.border.color = style.rail.border.color.scale_alpha(alpha);
    style.handle.background = accent.into();
    style.handle.border_color = style.handle.border_color.scale_alpha(alpha);
    style
}

pub fn caption(cue: &str, placement: Placement) -> Element<'_> {
    let label = text(cue)
        .color(Color::WHITE)
        .font(Font::with_name("Segoe UI Variable Text"))
        .size(placement.font_size)
        .align_x(iced::Center)
        .shaping(text::Shaping::Advanced)
        .wrapping(text::Wrapping::WordOrGlyph);
    let backdrop = container(label)
        .padding([3., 10.])
        .clip(true)
        .style(|_: &Theme| {
            container::Style::default()
                .background(Color::BLACK.scale_alpha(207. / 255.))
                .border(border::rounded(3))
        });
    container(backdrop)
        .center_x(Fill)
        .align_bottom(Fill)
        .padding(iced::Padding {
            left: placement.side,
            right: placement.side,
            bottom: placement.bottom,
            top: TITLE,
        })
        .into()
}

pub fn render(probe: &Probe, layout: &TransportLayout) -> Element<'static> {
    let state = &probe.playback;
    let interactive = probe.chrome.interactive();
    let (top, bottom) = offsets(layout, probe.chrome.opacity);
    let alpha = if probe.caption.revision().is_some() {
        probe.chrome.opacity
    } else {
        1. // DirectComposition fades the UI visual when it has no cue.
    };
    let brush = if state.video_source().is_some() {
        OVERLAY
    } else {
        PANEL
    };
    let panel = move |theme: &Theme| {
        container::Style::default()
            .background(brush.scale_alpha(alpha))
            .color(theme.palette().text.scale_alpha(alpha))
    };
    let command = |glyph: &'static str, action: Option<Message>| {
        let enabled = action.is_some();
        button(container(text(glyph).font(ICON).size(16)).center(Fill))
            .on_press_maybe(action.filter(|_| interactive))
            .style(move |_: &Theme, status| {
                let (fill, ink) = match status {
                    button::Status::Hovered => (15, 255),
                    button::Status::Pressed => (10, 197),
                    button::Status::Disabled if !enabled => (0, 93),
                    _ => (0, 255),
                };
                button::Style {
                    background: Some(Color::WHITE.scale_alpha(fill as f32 / 255. * alpha).into()),
                    text_color: Color::WHITE.scale_alpha(ink as f32 / 255. * alpha),
                    border: border::rounded(18),
                    ..Default::default()
                }
            })
            .padding(0)
            .width(36)
            .height(36)
    };
    let mut root = column![].width(Fill).height(Fill);
    if layout.shows(TransportLayout::TITLE) {
        root = root.push(
            float(
                container(text("Media Player").size(12))
                    .padding(6)
                    .height(TITLE)
                    .width(Fill)
                    .clip(true)
                    .style(panel),
            )
            .translate(move |_, _| Vector::new(0., top))
            .style(|_| float::Style::default()),
        );
    }
    root = if let Some(detail) = &probe.error {
        root.push(container(container(text(detail.clone())).padding(12).style(panel)).center(Fill))
    } else {
        root.push(Space::new().height(Fill))
    };
    let mut footer = column![].width(Fill).height(Fill);
    if layout.shows(TransportLayout::PROGRESS) {
        let duration = state.duration.max(0.);
        let position = probe.scrub.unwrap_or(state.position).clamp(0., duration);
        let rail = row![
            text(clock(position))
                .size(12)
                .width(layout.clock_width as f32),
            Element::new(Rail {
                position,
                duration,
                enabled: state.can_seek() && interactive,
                generation: state.generation,
                alpha,
            }),
            text(clock(duration - position))
                .size(12)
                .align_x(iced::Right)
                .width(layout.clock_width as f32),
        ]
        .padding([0., layout.timeline_inset as f32])
        .height(34)
        .align_y(iced::Center);
        footer = footer.push(rail);
    }
    let size = layout.play_size as f32;
    if size > 0. {
        let symbol = if state.playing() {
            "\u{e62e}"
        } else {
            "\u{f5b0}"
        };
        let play = button(
            container(text(symbol).font(ICON).size(22))
                .center(Fill)
                .style(move |_: &Theme| {
                    container::Style::default()
                        .border(border::rounded(50))
                        .background(PANEL.scale_alpha(alpha))
                }),
        )
        .width(size)
        .height(size)
        .padding(if size <= 36. { 2 } else { 4 })
        .style(move |_, status| play_style(status, alpha))
        .on_press_maybe(interactive.then_some(Message::PlayPause));
        let mut center = row![].spacing(8).align_y(iced::Center);
        if layout.shows(TransportLayout::SKIP) {
            center = center
                .push(command(
                    "\u{ed3c}",
                    state.can_seek().then_some(Message::Back),
                ))
                .push(play)
                .push(command(
                    "\u{ed3d}",
                    state.can_seek().then_some(Message::Forward),
                ));
        } else {
            center = center.push(play);
        }
        let mut right = row![].align_y(iced::Center).spacing(8);
        if layout.shows(TransportLayout::VOLUME) {
            right = right.push(
                slider(0..=100, state.volume.clamp(0, 100) as u32, move |v| {
                    if interactive {
                        Message::Volume(v)
                    } else {
                        Message::Activity
                    }
                })
                .style(move |theme, status| slider_style(theme, status, alpha))
                .width(90),
            );
        }
        right = right.push(command(
            if probe.fullscreen {
                "\u{e73f}"
            } else {
                "\u{e740}"
            },
            Some(Message::Fullscreen),
        ));
        footer = footer.push(
            row![
                Space::new().width(Fill),
                center,
                container(right).width(Fill).align_x(iced::Right)
            ]
            .height(Fill)
            .align_y(iced::Center),
        );
    }
    root.push(
        float(
            container(footer)
                .padding(iced::Padding {
                    bottom: layout.bottom_inset as f32,
                    ..Default::default()
                })
                .height(layout.footer_height as f32)
                .width(Fill)
                .clip(true)
                .style(panel),
        )
        .translate(move |_, _| Vector::new(0., bottom))
        .style(|_| float::Style::default()),
    )
    .into()
}

#[test]
fn pointer_protection_and_travel_follow_the_title_and_footer() {
    for full in [true, false] {
        let size = Size::new(1280., 720.);
        let layout = TransportLayout::calculate(true, true, full, false, false, 1280., 720.);
        assert_eq!(
            contains(&layout, size, Point::new(100., 10.)),
            layout.shows(TransportLayout::TITLE)
        );
        let start = size.height - layout.footer_height as f32;
        assert!(contains(&layout, size, Point::new(640., start)));
        assert!(!contains(&layout, size, Point::new(640., start - 0.5)));
        assert!(!contains(&layout, size, Point::new(1280., start + 1.)));
        assert_eq!(offsets(&layout, 1.), (0., 0.));
        let (top, bottom) = offsets(&layout, 0.5);
        assert_eq!(top, -16.);
        assert_eq!(bottom, 0.5 * 104_f32.min(layout.footer_height as f32));
    }
}

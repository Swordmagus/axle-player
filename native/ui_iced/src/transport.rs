use crate::Message;
use iced::{
    Color, Element, Fill, Font, Theme, border, gradient,
    widget::{Space, button, column, container, row, slider, text},
};
use media_player_client::{PlaybackState, RingPalette, TransportLayout};
use std::sync::OnceLock;

const ICON: Font = Font::with_name("Media Player Fluent Icons");
const PANEL: Color = Color::from_rgb8(21, 21, 21);

fn clock(value: f64) -> String {
    let total = value.max(0.) as u64;
    format!("{}:{:02}:{:02}", total / 3600, total / 60 % 60, total % 60)
}

fn play_style(_: &Theme, status: button::Status) -> button::Style {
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
        gradient = gradient.add_stop(palette.offsets[index], rgb);
    }
    button::Style {
        background: Some(iced::Gradient::from(gradient).into()),
        border: border::rounded(50),
        text_color: Color::WHITE,
        ..Default::default()
    }
}

fn slider_style(theme: &Theme, status: slider::Status) -> slider::Style {
    let mut style = slider::default(theme, status).with_circular_handle(6.);
    let accent = Color::from_rgb8(237, 117, 37);
    style.rail.width = 4.;
    style.rail.backgrounds = (accent.into(), Color::from_rgb8(130, 130, 130).into());
    style.handle.background = accent.into();
    style
}

pub fn render(
    state: &PlaybackState,
    layout: &TransportLayout,
    full: bool,
    detail: String,
) -> Element<'static, Message> {
    let panel = |_: &Theme| container::Style::default().background(PANEL);
    let command = |glyph: &'static str, action: Option<Message>| {
        button(container(text(glyph).font(ICON).size(16)).center(Fill))
            .on_press_maybe(action)
            .style(button::text)
            .padding(0)
            .width(36)
            .height(36)
    };
    let mut root = column![].width(Fill).height(Fill);
    if layout.shows(TransportLayout::TITLE) {
        root = root.push(
            container(text("Media Player").size(12))
                .padding(6)
                .height(32)
                .width(Fill)
                .clip(true)
                .style(panel),
        );
    }
    root = root.push(
        container(text(detail))
            .center(Fill)
            .style(|_: &Theme| container::Style::default().background(Color::BLACK)),
    );
    let mut footer = column![].width(Fill).height(Fill);
    if layout.shows(TransportLayout::PROGRESS) {
        let duration = if state.can_seek() {
            state.duration
        } else {
            0.001
        };
        let position = state.position.clamp(0., duration);
        let rail = row![
            text(clock(position))
                .size(12)
                .width(layout.clock_width as f32),
            slider(0.0..=duration, position, Message::Seek)
                .step(0.1)
                .style(slider_style),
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
                .style(|_: &Theme| {
                    container::Style::default()
                        .border(border::rounded(50))
                        .background(PANEL)
                }),
        )
        .width(size)
        .height(size)
        .padding(if size <= 36. { 2 } else { 4 })
        .style(play_style)
        .on_press(Message::PlayPause);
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
                slider(0..=100, state.volume.clamp(0, 100) as u32, Message::Volume)
                    .style(slider_style)
                    .width(90),
            );
        }
        right = right.push(command(
            if full { "\u{e73f}" } else { "\u{e740}" },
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
    .into()
}

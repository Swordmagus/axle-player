use gpui::Role;
use gpui::{
    Context, Div, FocusHandle, FontWeight, SharedString, Stateful, Window, div, prelude::*, px,
    rgb, rgba,
};

use crate::{Command, MediaApp, appearance::Palette, controls::ui_button};

pub(super) struct Properties {
    title: &'static str,
    content: Content,
    previous_focus: FocusHandle,
}

enum Content {
    Fields(Vec<(&'static str, String)>),
    BugReports,
}

impl MediaApp {
    pub(super) fn show_properties(
        &mut self,
        title: &'static str,
        fields: Vec<(&'static str, String)>,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.show_inspector(title, Content::Fields(fields), window, cx);
    }

    pub(super) fn show_bug_reports(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.show_inspector("Bug reports", Content::BugReports, window, cx);
    }

    pub(super) fn reports_open(&self) -> bool {
        self.properties.as_ref().is_some_and(|p| matches!(p.content, Content::BugReports))
    }

    fn show_inspector(&mut self, title: &'static str, content: Content, window: &mut Window, cx: &mut Context<Self>) {
        let previous_focus = self
            .menu_return_focus
            .clone()
            .or_else(|| window.focused(cx))
            .unwrap_or_else(|| self.focus.clone());
        self.properties = Some(Properties {
            title,
            content,
            previous_focus,
        });
        self.transport_windows.close(cx);
        window.focus(&self.properties_focus, cx);
        cx.notify();
    }

    pub(super) fn close_properties(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if let Some(dialog) = self.properties.take() {
            window.focus(&dialog.previous_focus, cx);
            cx.notify();
        }
    }
}

pub(super) fn layer(id: &'static str) -> Stateful<Div> {
    div()
        .id(id)
        .absolute()
        .inset_0()
        .flex()
        .items_center()
        .justify_center()
        .bg(rgba(0x00000066))
        .occlude()
}

pub(super) fn surface(
    id: &'static str,
    title: &'static str,
    width: f32,
    height: f32,
    p: Palette,
) -> Stateful<Div> {
    div()
        .id(id)
        .role(Role::Dialog)
        .aria_label(title)
        .w(px(width))
        .max_w_full()
        .max_h(px((height - 24.0).max(0.0)))
        .m(px(12.0))
        .flex()
        .flex_col()
        .rounded(px(8.0))
        .border_1()
        .border_color(rgba(p.border))
        .bg(rgb(p.popup))
        .text_color(rgb(p.text))
        .shadow_lg()
}

pub(super) fn properties(
    view: &MediaApp,
    data: &Properties,
    height: f32,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let p = view.palette();
    let margin = if height < 400.0 { 12.0 } else { 24.0 };
    let Content::Fields(fields) = &data.content else {
        return crate::bug_report::dialog(view, height, cx);
    };
    let fields = fields.iter().map(|(label, value)| {
        // Give the layout natural break opportunities in long paths while exposing
        // the original, copyable spelling to assistive technology.
        let readable: SharedString = value
            .replace('\\', "\\\u{200b}")
            .replace('/', "/\u{200b}")
            .into();
        div()
            .flex()
            .flex_col()
            .gap(px(2.0))
            .child(
                div()
                    .id((*label, 1usize))
                    .role(Role::Label)
                    .aria_value(*label)
                    .text_size(px(12.0))
                    .text_color(rgb(p.muted))
                    .child(*label),
            )
            .child(
                div()
                    .id((*label, 0usize))
                    .overflow_x_scroll()
                    .role(Role::Label)
                    .aria_value(value.clone())
                    .text_size(px(14.0))
                    .child(readable),
            )
    });
    layer("properties-modal").child(
        surface("properties-dialog", data.title, 456.0, height, p)
            .tab_group()
            .overflow_hidden()
            .child(
                div()
                    .id("properties-fields")
                    .min_h(px(0.))
                    .overflow_y_scroll()
                    .flex()
                    .flex_col()
                    .p(px(margin))
                    .gap(px(12.0))
                    .child(
                        div()
                            .text_size(px(20.0))
                            .font_weight(FontWeight::SEMIBOLD)
                            .child(data.title),
                    )
                    .children(fields),
            )
            .child(
                div()
                    .flex_none()
                    .flex()
                    .justify_end()
                    .border_t_1()
                    .border_color(rgba(p.border))
                    .bg(rgba(p.surface))
                    .px(px(margin))
                    .py(px(12.0))
                    .child(
                        ui_button("properties-ok", "OK", Command::CloseProperties, true, cx)
                            .track_focus(&view.properties_focus)
                            .w(px(92.0))
                            .bg(rgb(p.accent))
                            .text_color(rgb(p.accent_ink))
                            .child("OK"),
                    ),
            ),
    )
}

#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use std::{cell::Cell, rc::Rc, time::Instant};

use gpui::{
    AccessibleAction, Bounds, Context, Div, FontWeight, Role, Stateful, Toggled, Window, div, img,
    point, prelude::*, px, rgb, rgba, size,
};

use super::{
    Fill, anchored_button, body, command_button, library_fill, settings_divider, video_tabs,
};
use crate::{
    Command, MediaApp, Menu, Page, TITLE_HEIGHT,
    appearance::{Palette, Theme},
    browser::SettingsSection,
    controls::{
        button, glyph, menu_control, menu_toggle, player_mark, system_glyph, track_menu_anchor,
        ui_button,
    },
    media_extension, media_title,
    playback::TransportLayout,
};

fn open_controls(view: &MediaApp, cx: &Context<MediaApp>) -> Stateful<Div> {
    let welcome =
        view.page == Page::Home && view.recent.is_empty() && view.library_query.is_empty();
    let palette = view.palette();
    track_menu_anchor(
        div()
            .id("open-split")
            .flex()
            .flex_none()
            .items_center()
            .rounded(px(4.0))
            .bg(rgba(0xffffff12))
            .when(welcome, |split| {
                split
                    .bg(rgb(palette.accent))
                    .text_color(rgb(palette.accent_ink))
            })
            .border_1()
            .border_color(rgba(0xffffff14))
            .text_size(px(14.0))
            .child(
                ui_button("open-files", "Open file(s)", Command::OpenFiles, true, cx)
                    .gap(px(7.0))
                    .px(px(10.0))
                    .child(glyph("\u{e838}", 14.0))
                    .child("Open file(s)"),
            )
            .child(menu_toggle(
                menu_control(
                    "open-menu",
                    "Open options",
                    Command::ToggleMenu(Menu::Open),
                    view,
                    cx,
                )
                .w(px(34.0))
                .border_l_1()
                .border_color(rgba(0xffffff12))
                .child(glyph("\u{e70d}", 10.0)),
                view,
                Menu::Open,
                cx,
            )),
        view,
        Menu::Open,
    )
}

fn home_welcome(view: &MediaApp, available: f32, cx: &Context<MediaApp>) -> Stateful<Div> {
    let artwork = if available >= 720.0 { 264.0 } else { 168.0 };
    let stack = available < 420.0;
    div().id("home-welcome").min_h_0().overflow_y_scroll().flex_1().child(
        div()
            .min_h_full()
            .flex()
            .items_center()
            .justify_center()
            .when(available >= 720.0, |row| row.pt(px(44.0)))
            .child(
                div()
                    .w_full()
                    .max_w(px(670.0))
                    .flex()
                    .items_center()
                    .when(stack, |panel| panel.flex_col())
                    .gap(px(if available >= 720.0 { 32.0 } else { 12.0 }))
                    .py(px(12.0))
                    .child(if view.options.home_gradient {
                        img(view.options.assets.join("HomeGradient.png"))
                            .size(px(artwork))
                            .flex_none()
                            .object_fit(gpui::ObjectFit::Contain)
                            .into_any_element()
                    } else {
                        player_mark(artwork).into_any_element()
                    })
                    .child(
                        div()
                            .min_w_0()
                            .max_w(px(416.0))
                            .flex()
                            .flex_col()
                            .items_start()
                            .gap(px(8.0))
                            .child(
                                div()
                                    .text_size(px(28.0))
                                    .line_height(px(36.0))
                                    .font_weight(FontWeight::SEMIBOLD)
                                    .child("Meet the new Media Player"),
                            )
                            .child(
                                div()
                                    .text_color(rgb(view.palette().muted))
                                    .line_height(px(20.0))
                                    .child("Use this app to play your audio and video files and explore your personal libraries."),
                            )
                            .child(open_controls(view, cx)),
                    ),
            ),
    )
}

fn navigation_marker(
    rows: Rc<Cell<[Option<Bounds<gpui::Pixels>>; crate::navigation::ROWS]>>,
    pose: crate::navigation::Pose,
    selected: Page,
    palette: Palette,
) -> impl IntoElement {
    gpui::canvas(
        |_, _, _| {},
        move |_, (), window, _| {
            let rows = rows.get();
            let Some(target) = rows[selected as usize] else {
                return;
            };
            let centers = rows.map(|r| f32::from(r.unwrap_or(target).center().y));
            let (top, height) = pose.geometry(centers, selected);
            let bounds = Bounds::new(point(target.left(), px(top)), size(px(3.0), px(height)));
            let paint = |window: &mut Window, ink| {
                let mut mark = gpui::fill(bounds, rgb(ink));
                mark.corner_radii = px(1.5).into();
                window.paint_quad(mark);
            };
            paint(window, palette.accent);
            if palette.high_contrast {
                let pointer = window.mouse_position();
                for (i, row) in rows.iter().enumerate() {
                    if let Some(row) = row
                        && (i == selected as usize || row.contains(&pointer))
                    {
                        window.with_content_mask(
                            Some(gpui::ContentMask { bounds: *row }),
                            |window| paint(window, palette.accent_ink),
                        );
                    }
                }
            }
        },
    )
    .absolute()
    .inset_0()
}

fn sidebar_toggle(view: &MediaApp, cx: &Context<MediaApp>) -> Stateful<Div> {
    let button = ui_button(
        "sidebar-toggle",
        "Navigation",
        Command::ToggleSidebar,
        true,
        cx,
    )
    .w(px(40.0))
    .flex_none()
    .aria_expanded(view.sidebar_open)
    .child(system_glyph("\u{e700}", 16.0));
    [true, false].into_iter().fold(button, |button, open| {
        let action = if open {
            AccessibleAction::Expand
        } else {
            AccessibleAction::Collapse
        };
        let entity = cx.weak_entity();
        button.on_a11y_action(action, move |_, window, cx| {
            let _ = entity.update(cx, |view, cx| {
                if view.sidebar_open != open {
                    view.command(Command::ToggleSidebar, window, cx);
                }
            });
        })
    })
}

#[derive(Clone, Copy)]
struct SidebarLayout {
    width: f32,
    sidebar: f32,
    wide: bool,
    expanded: bool,
    pose: crate::navigation::Pose,
}

fn navigation_panel(
    view: &MediaApp,
    nav: SidebarLayout,
    window: &Window,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let SidebarLayout {
        width,
        sidebar,
        wide,
        expanded,
        pose,
    } = nav;
    let palette = view.palette();
    let row_bounds = Rc::new(Cell::new([None; crate::navigation::ROWS]));
    let pages = [
        (Page::Home, "\u{e80f}"),
        (Page::Music, "\u{e940}"),
        (Page::Videos, "\u{e8b2}"),
        (Page::Queue, "\u{e93f}"),
        (Page::Playlists, "\u{ed3b}"),
    ];
    let item = |page: Page, icon| {
        let selected = page == view.page;
        let rows = Rc::clone(&row_bounds);
        button(page.title(), page.title(), Command::Page(page), true, cx)
            .relative()
            .h(px(36.0))
            .flex_none()
            .w_full()
            .justify_start()
            .pl(px(12.0))
            .gap(px(16.0))
            .when(selected, |button| {
                button
                    .bg(palette.navigation_fill())
                    .when(palette.high_contrast, |button| {
                        button.text_color(rgb(palette.accent_ink))
                    })
            })
            .hover(move |style| {
                if palette.high_contrast {
                    style.bg(rgb(palette.accent)).text_color(rgb(palette.accent_ink))
                } else {
                    style.bg(rgba(0xffffff0f))
                }
            })
            .active(move |style| {
                if palette.high_contrast {
                    style.bg(rgb(palette.accent)).text_color(rgb(palette.accent_ink))
                } else {
                    style.bg(rgba(0xffffff0a))
                }
            })
            .when(palette.high_contrast, |button| {
                button.focus_visible(move |style| {
                    style.border_1().border_color(rgb(if selected {
                        palette.accent_ink
                    } else {
                        palette.text
                    }))
                })
            })
            .child(glyph(icon, 16.0))
            .when(expanded, |button| button.child(page.title()))
            .child(
                gpui::canvas(
                    move |bounds, _, _| {
                        let mut current = rows.get();
                        current[page as usize] = Some(bounds);
                        rows.set(current);
                    },
                    |_, (), _, _| {},
                )
                .absolute()
                .inset_0(),
            )
    };
    let search = if expanded {
        crate::search::field(view, window, cx)
    } else {
        ui_button("library-search", "Search", Command::Search, true, cx)
            .child(glyph("\u{e721}", 12.0))
    };
    div()
        .id("navigation")
        .overflow_y_scroll()
        .relative()
        .w(px(if expanded {
            320.0_f32.min(width - 8.0)
        } else {
            sidebar
        }))
        .h_full()
        .flex_none()
        .px(px(4.0))
        .pt(px(TITLE_HEIGHT + if wide { 16.0 } else { 0.0 }))
        .pb(px(6.0))
        .gap(px(4.0))
        .flex()
        .flex_col()
        .bg(rgb(palette.pane_end))
        .child(
            div()
                .absolute()
                .inset_0()
                .flex()
                .flex_col()
                .child(
                    div()
                        .w_full()
                        .h(gpui::relative(0.56))
                        .bg(palette.navigation_material(false)),
                )
                .child(
                    div()
                        .w_full()
                        .flex_1()
                        .bg(palette.navigation_material(true)),
                ),
        )
        .when(!wide, |panel| panel.child(sidebar_toggle(view, cx)))
        .child(search.flex_none().mb(px(10.0)))
        .text_size(px(14.0))
        .children(pages[..3].iter().map(|&(page, icon)| item(page, icon)))
        .child(div().w_full().h(px(1.0)).bg(rgba(palette.border)))
        .children(pages[3..].iter().map(|&(page, icon)| item(page, icon)))
        .child(div().flex_1())
        .child(item(Page::Settings, "\u{e713}").mb(px(1.0)))
        .child(navigation_marker(Rc::clone(&row_bounds), pose, view.page, palette))
}

fn recent_media_grid(
    view: &MediaApp,
    entries: &[&std::path::PathBuf],
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    div()
        .id("media-list")
        .flex()
        .flex_wrap()
        .gap(px(16.0))
        .overflow_y_scroll()
        .flex_1()
        .children(entries.iter().enumerate().map(|(index, path)| {
            let path = (*path).clone();
            let thumbnail = view.thumbnails.get(&path).and_then(|image| image.clone());
            let fallback = thumbnail.is_none();
            div()
                .id(("library-item", index))
                .w(px(168.0))
                .h(px(208.0))
                .flex_none()
                .px(px(4.0))
                .py(px(4.0))
                .rounded(px(4.0))
                .hover(|style| style.bg(rgba(0xffffff0f)))
                .cursor_pointer()
                .role(Role::Button)
                .aria_label(media_title(&path))
                .focusable()
                .tab_stop(true)
                .child(
                    div()
                        .h(px(160.0))
                        .w_full()
                        .rounded(px(4.0))
                        .overflow_hidden()
                        .bg(rgb(0x171717))
                        .flex()
                        .items_center()
                        .justify_center()
                        .when(fallback, |tile| {
                            tile.child(glyph(
                                if media_extension(&path) == Some(true) {
                                    "\u{e8b2}"
                                } else {
                                    "\u{e940}"
                                },
                                28.0,
                            ))
                        })
                        .when_some(thumbnail, |tile, image| {
                            tile.child(img(image).size_full().object_fit(gpui::ObjectFit::Cover))
                        }),
                )
                .child(
                    div()
                        .mt(px(5.0))
                        .text_size(px(14.0))
                        .truncate()
                        .font_weight(FontWeight::SEMIBOLD)
                        .child(media_title(&path)),
                )
                .on_click(cx.listener(move |view, _, _, cx| view.open_path(path.clone(), cx)))
        }))
}

pub(crate) fn library(
    view: &MediaApp,
    layout: &TransportLayout,
    width: f32,
    height: f32,
    window: &Window,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let palette = view.palette();
    let short = height - TITLE_HEIGHT - (layout.footer_height as f32) < 352.0;
    let wide = width >= 1100.0;
    let expanded = wide || view.sidebar_open;
    let sidebar = if wide {
        320.0
    } else if width >= 500.0 {
        48.0
    } else {
        0.0
    };
    let drawer = !wide && view.sidebar_open;
    let content_width = width - sidebar;
    let margin = if content_width >= 640.0 {
        56.0
    } else if content_width >= 480.0 {
        24.0
    } else {
        16.0
    };
    let available = content_width - margin * 2.0;
    let stack_heading = available - (if sidebar == 0.0 { 48.0 } else { 0.0 }) < 300.0;
    let welcome =
        view.page == Page::Home && view.recent.is_empty() && view.library_query.is_empty();
    let (pose, moving) = crate::navigation::Motion::sample(
        view.navigation_motion.as_ref(),
        view.page,
        Instant::now(),
        cx.reduce_motion(),
    );
    if moving && (sidebar > 0.0 || drawer) {
        window.request_animation_frame();
    }
    let mut entries: Vec<_> = view.recent.iter().collect();
    if !view.library_query.is_empty() {
        entries.retain(|path| {
            media_title(path)
                .to_lowercase()
                .contains(&view.library_query)
        });
    }
    entries.truncate(30);
    let section = div()
        .id("library")
        .absolute()
        .left(px(0.0))
        .right(px(0.0))
        .top(px(0.0))
        .bottom(px(layout.footer_height as f32))
        .flex()
        .bg(rgb(palette.content_end));
    let nav = SidebarLayout {
        width,
        sidebar,
        wide,
        expanded,
        pose,
    };
    section
        .when(sidebar > 0.0 && !drawer, |library| {
            library.child(navigation_panel(view, nav, window, cx))
        })
        .when(drawer && sidebar > 0.0, |library| {
            library.child(div().w(px(sidebar)).flex_none())
        })
        .child(
            div()
                .id(("library-content", view.page as usize))
                .relative()
                .min_w(px(0.0))
                .flex_1()
                .h_full()
                .px(px(margin))
                .pt(px(TITLE_HEIGHT + if short { 4.0 } else { 8.0 }))
                .pb(px(if short { 4.0 } else { 24.0 }))
                .when(short, |page| page.overflow_y_scroll())
                .bg(palette.page_material())
                .flex()
                .flex_col()
                .child(
                    div()
                        .w_full()
                        .flex()
                        .flex_none()
                        .items_center()
                        .justify_between()
                        .gap(px(12.0))
                        .when(stack_heading, |header| {
                            header.flex_col().items_start().gap(px(4.0))
                        })
                        .child(
                            div()
                                .flex()
                                .min_w(px(0.0))
                                .items_center()
                                .gap(px(10.0))
                                .when(sidebar == 0.0, |heading| heading.child(sidebar_toggle(view, cx)))
                                .child(
                                    div()
                                        .truncate()
                                        .font_family("Segoe UI Variable Display")
                                        .text_size(px(if short { 20.0 } else { 40.0 }))
                                        .line_height(px(if short { 28.0 } else { 52.0 }))
                                        .font_weight(FontWeight::SEMIBOLD)
                                        .child(view.page.heading()),
                                ),
                        )
                        .when(view.page == Page::Videos && available >= 560.0, |header| {
                            header.child(video_tabs(view, cx)).child(div().flex_1())
                        })
                        .when(
                            (view.page == Page::Home && (!welcome || short))
                                || view.page == Page::Queue,
                            |header| header.child(open_controls(view, cx)),
                        )
                        .when(
                            matches!(view.page, Page::Music | Page::Videos)
                                && !view.browser.items(view.page).is_empty(),
                            |header| {
                                header.child(command_button(
                                    "add-library-folder",
                                    "Add folder",
                                    "\u{e8f4}",
                                    Command::LibraryFolder(view.page == Page::Music),
                                    false,
                                    palette,
                                    cx,
                                ))
                            },
                        ),
                )
                .when(view.page == Page::Videos && available < 560.0, |content| {
                    content.child(video_tabs(view, cx))
                })
                .when(view.page != Page::Home, |content| {
                    // Keep a usable viewport for virtual lists under their
                    // toolbars. The outer page scrolls in a short window.
                    let page_body = body(view, available, cx)
                        .when(short, |body| body.min_h(px(260.0)));
                    content.child(page_body)
                })
                .when(view.page == Page::Home && !welcome, |content| {
                    content.child(
                        div()
                            .mt(px(if short { 4.0 } else { 28.0 }))
                            .mb(px(if short { 4.0 } else { 26.0 }))
                            .text_size(px(if short { 14.0 } else { 20.0 }))
                            .font_weight(FontWeight::SEMIBOLD)
                            .child("Recent media"),
                    )
                })
                .when(welcome && short, |content| {
                    content.child(
                        div()
                            .mt(px(12.0))
                            .text_color(rgb(palette.muted))
                            .child("Open a file or drop music and videos here."),
                    )
                })
                .when(welcome && !short, |content| {
                    content.child(home_welcome(view, available, cx))
                })
                .when(!welcome && view.page == Page::Home, |content| {
                    content.child(recent_media_grid(view, &entries, cx))
                })
                .when(!welcome && view.page == Page::Home, |content| {
                    content.child(
                        div()
                            .text_color(rgb(palette.muted))
                            .text_size(px(12.0))
                            .child(format!(
                                "{} {}",
                                entries.len(),
                                if entries.len() == 1 { "item" } else { "items" }
                            )),
                    )
                }),
        )
        .when(drawer, |main| {
            main.child(
                div()
                    .id("navigation-dismiss")
                    .absolute()
                    .inset_0()
                    .bg(rgba(0x00000033))
                    .on_click(cx.listener(|view, _, _, cx| {
                        view.sidebar_open = false;
                        cx.notify();
                    })),
            )
            .child(
                navigation_panel(view, nav, window, cx)
                    .absolute()
                    .top(px(0.0))
                    .left(px(0.0))
                    .bottom(px(0.0))
                    .block_mouse_except_scroll(),
            )
        })
}

fn settings_group(title: &'static str) -> Div {
    div()
        .w_full()
        .flex_none()
        .flex()
        .flex_col()
        .gap(px(2.0))
        .child(
            div()
                .ml(px(1.0))
                .mb(px(4.0))
                .text_size(px(14.0))
                .font_weight(FontWeight::SEMIBOLD)
                .child(title),
        )
}

fn settings_card(
    view: &MediaApp,
    id: &'static str,
    title: &'static str,
    icon: &'static str,
    section: SettingsSection,
    summary: impl Into<gpui::SharedString>,
    cx: &Context<MediaApp>,
) -> Div {
    let palette = view.palette();
    let summary = summary.into();
    let expanded = view.browser.settings.contains(&section);
    let symbol = if section == SettingsSection::Theme {
        system_glyph(icon, 20.0)
    } else {
        glyph(icon, 20.0)
    };
    let action = match section {
        SettingsSection::Music | SettingsSection::Video => {
            let music = section == SettingsSection::Music;
            Some(
                command_button(
                    (id, 0usize),
                    "Add folder",
                    "\u{e8f4}",
                    Command::LibraryFolder(music),
                    false,
                    palette,
                    cx,
                )
                .aria_label(if music {
                    "Add music folder"
                } else {
                    "Add video folder"
                }),
            )
        }
        SettingsSection::Refresh => Some(command_button(
            "refresh-library",
            if view.browser.scanning {
                "Refreshing…"
            } else {
                "Refresh"
            },
            "",
            Command::RefreshLibraries,
            false,
            palette,
            cx,
        )),
        _ => None,
    };
    let trigger = button(id, title, Command::SettingsSection(section), true, cx)
        .w_full()
        .h_full()
        .px(px(16.0))
        .justify_start()
        .when(!palette.light && !palette.high_contrast, |row| {
            row.bg(library_fill(palette, Fill::Header))
        })
        .hover(move |style| style.bg(library_fill(palette, Fill::Hover)))
        .focus_visible(move |style| style.border_1().border_color(rgb(palette.text)))
        .aria_expanded(expanded)
        .child(div().flex_none().w(px(42.0)).child(symbol))
        .child(div().flex_1().min_w_0().child(title))
        .when(action.is_some(), |row| row.child(div().flex_none().w(px(112.0))))
        .when(action.is_none(), |row| {
            row.child(div().min_w_0().truncate().child(summary))
        })
        .child(div().ml(px(12.0)).flex_none().child(system_glyph(
            if expanded { "\u{e70e}" } else { "\u{e70d}" },
            12.0,
        )));
    let trigger = [true, false].into_iter().fold(trigger, |trigger, expand| {
        let view = cx.weak_entity();
        let action = if expand {
            AccessibleAction::Expand
        } else {
            AccessibleAction::Collapse
        };
        trigger.on_a11y_action(action, move |_, window, cx| {
            let _ = view.update(cx, |view, cx| {
                if view.browser.settings.contains(&section) != expand {
                    view.command(Command::SettingsSection(section), window, cx);
                }
            });
        })
    });
    // The optional action is a sibling so Add folder/Refresh never toggles
    // the section. The rest of the full-width header is the expander target.
    div()
        .flex_none()
        .rounded(px(4.0))
        .overflow_hidden()
        .when(palette.light || palette.high_contrast, |card| {
            card.bg(rgba(palette.surface))
        })
        .flex()
        .flex_col()
        .child(
            div()
                .relative()
                .w_full()
                .h(px(68.0))
                .flex_none()
                .child(trigger)
                .when_some(action, |header, button| {
                    header.child(
                        button
                            .absolute()
                            .top(px(18.0))
                            .right(px(42.0))
                            .block_mouse_except_scroll(),
                    )
                }),
        )
}

fn settings_detail(palette: Palette) -> Div {
    div()
        .w_full()
        .when(!palette.light && !palette.high_contrast, |body| {
            body.bg(library_fill(palette, Fill::Card))
        })
        .border_t_1()
        .border_color(settings_divider(palette))
        .pl(px(58.0))
        .pr(px(16.0))
        .pt(px(12.0))
        .pb(px(16.0))
        .flex()
        .flex_col()
        .gap(px(8.0))
        .items_start()
}

fn settings_libraries(view: &MediaApp, cx: &Context<MediaApp>) -> Div {
    let palette = view.palette();
    let library_rows = [
        (true, "music-paths", "Music library locations", SettingsSection::Music),
        (false, "video-paths", "Video library locations", SettingsSection::Video),
    ]
    .into_iter()
    .map(|(audio, id, title, section)| {
        let folders = &view.browser.data.locations[usize::from(!audio)];
        let expanded = view.browser.settings.contains(&section);
        settings_card(view, id, title, "\u{e8b7}", section, "", cx).when(expanded, |card| {
            card.child(
                div()
                    .flex()
                    .flex_col()
                    .items_start()
                    .children(folders.iter().enumerate().map(|(index, folder)| {
                        let label = folder.to_string_lossy().into_owned();
                        let target = view.browser.location_row(audio, index);
                        div()
                            .w_full()
                            .min_h(px(52.0))
                            .when(!palette.light && !palette.high_contrast, |row| {
                                row.bg(library_fill(palette, Fill::Card))
                            })
                            .pl(px(58.0))
                            .pr(px(44.0))
                            .py(px(8.0))
                            .border_t_1()
                            .border_color(settings_divider(palette))
                            .flex()
                            .items_center()
                            .gap(px(12.0))
                            .child(
                                div()
                                    .flex_1()
                                    .min_w(px(0.0))
                                    .line_clamp(2)
                                    .overflow_hidden()
                                    .child(label.clone()),
                            )
                            .child(
                                ui_button(
                                    (id, target.element_id()),
                                    format!("Remove {label}"),
                                    Command::RemoveLibraryFolder(audio, target),
                                    true,
                                    cx,
                                )
                                .size(px(28.0))
                                .child(system_glyph("\u{e711}", 16.0)),
                            )
                    }))
                    .when(folders.is_empty(), |body| {
                        body.child(
                            settings_detail(palette)
                                .text_color(rgb(palette.muted))
                                .child("No folders added"),
                        )
                    }),
            )
        })
    });
    settings_group("Libraries").children(library_rows).child(
        settings_card(
            view,
            "refresh-libraries-details",
            "Refresh libraries",
            "\u{e90f}",
            SettingsSection::Refresh,
            "",
            cx,
        )
        .when(view.browser.settings.contains(&SettingsSection::Refresh), |card| {
            card.child(
                settings_detail(palette)
                    .child("Scan your saved music and video folders for changes."),
            )
        }),
    )
}

fn preference_radio(
    id: &'static str,
    label: &'static str,
    selected: bool,
    command: Command,
    palette: Palette,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let display = match label {
        "Zest" => "Zest (default color scheme)",
        "System accent" => "Use system setting",
        _ => label,
    };
    ui_button(id, label, command, true, cx)
        .when(!palette.light && !palette.high_contrast, |button| {
            button
                .hover(move |style| style.bg(library_fill(palette, Fill::Header)))
                .active(move |style| style.bg(library_fill(palette, Fill::Card)))
        })
        .role(Role::RadioButton)
        .aria_toggled(if selected { Toggled::True } else { Toggled::False })
        .justify_start()
        .gap(px(8.0))
        .focus_visible(move |style| style.border_1().border_color(rgb(palette.text)))
        .child(
            div()
                .size(px(20.0))
                .rounded_full()
                .border_1()
                .border_color(rgb(if selected {
                    palette.accent
                } else {
                    palette.muted
                }))
                .flex()
                .items_center()
                .justify_center()
                .when(selected, |ring| {
                    ring.bg(rgb(palette.accent)).child(
                        div()
                            .size(px(8.0))
                            .rounded_full()
                            .bg(rgb(palette.accent_ink)),
                    )
                }),
        )
        .child(display)
}

fn settings_personalization(view: &MediaApp, palette: Palette, cx: &Context<MediaApp>) -> Div {
    let accent = if view.appearance.system_accent {
        "Use system setting"
    } else {
        "Zest"
    };
    settings_group("Personalization")
        .child(
            settings_card(
                view,
                "app-theme",
                "App theme",
                "\u{e771}",
                SettingsSection::Theme,
                view.appearance.theme.label(),
                cx,
            )
            .when(view.browser.settings.contains(&SettingsSection::Theme), |card| {
                card.child(settings_detail(palette).children(Theme::ALL.into_iter().map(
                    |theme| {
                        preference_radio(
                            theme.label(),
                            theme.label(),
                            theme == view.appearance.theme,
                            Command::Theme(theme),
                            palette,
                            cx,
                        )
                    },
                )))
            }),
        )
        .child(
            settings_card(
                view,
                "accent-color",
                "Accent color",
                "\u{e790}",
                SettingsSection::Accent,
                accent,
                cx,
            )
            .when(view.browser.settings.contains(&SettingsSection::Accent), |card| {
                card.child(
                    settings_detail(palette)
                        .child(preference_radio(
                            "accent-zest",
                            "Zest",
                            !view.appearance.system_accent,
                            Command::Accent(false),
                            palette,
                            cx,
                        ))
                        .child(preference_radio(
                            "accent-system",
                            "System accent",
                            view.appearance.system_accent,
                            Command::Accent(true),
                            palette,
                            cx,
                        )),
                )
            }),
        )
}

fn settings_privacy(view: &MediaApp, palette: Palette, cx: &Context<MediaApp>) -> Div {
    settings_group("Privacy").child(
        div()
            .min_h(px(68.0))
            .rounded(px(5.0))
            .bg(library_fill(palette, Fill::Card))
            .px(px(16.0))
            .py(px(8.0))
            .flex()
            .items_center()
            .gap(px(22.0))
            .child(glyph("\u{e80f}", 20.0).flex_none())
            .child(div().flex_1().child("Remember recent media").child(
                div()
                    .text_size(px(12.0))
                    .text_color(rgb(palette.muted))
                    .child("Turning this off clears recent media. Your play queue is saved separately."),
            ))
            .child(
                ui_button(
                    "remember-recent",
                    "Remember recent media",
                    Command::RememberRecent,
                    true,
                    cx,
                )
                .role(Role::Switch)
                .aria_toggled(if view.browser.remember {
                    Toggled::True
                } else {
                    Toggled::False
                })
                .gap(px(8.0))
                .px(px(8.0))
                .child(if view.browser.remember { "Enabled" } else { "Disabled" })
                .child(
                    div()
                        .rounded_full()
                        .w(px(40.0))
                        .h(px(20.0))
                        .px(px(3.0))
                        .border_1()
                        .border_color(rgb(if view.browser.remember {
                            palette.accent
                        } else {
                            palette.muted
                        }))
                        .flex()
                        .items_center()
                        .when(view.browser.remember, |toggle| {
                            toggle.justify_end().bg(rgb(palette.accent))
                        })
                        .child(div().size(px(12.0)).rounded_full().bg(rgb(
                            if view.browser.remember {
                                palette.accent_ink
                            } else {
                                palette.muted
                            },
                        ))),
                ),
            ),
    )
}

fn settings_playback(view: &MediaApp, palette: Palette, cx: &Context<MediaApp>) -> Div {
    let subtitle = view
        .route_work
        .explanation(view.engine)
        .unwrap_or_else(|| "Automatic routes HDR, Dolby Vision, audio and disc media to the best installed engine.".into());
    settings_group("Playback").child(
        div()
            .min_h(px(68.0))
            .rounded(px(5.0))
            .bg(library_fill(palette, Fill::Card))
            .px(px(16.0))
            .py(px(8.0))
            .flex()
            .items_center()
            .gap(px(22.0))
            .child(glyph("\u{e768}", 20.0).flex_none())
            .child(
                div()
                    .flex_1()
                    .min_w_0()
                    .child("Playback engine")
                    .child(
                        div()
                            .text_size(px(12.0))
                            .text_color(rgb(palette.muted))
                            .truncate()
                            .child(subtitle),
                    ),
            )
            .child(anchored_button(
                "engine",
                view.pinned_engine.map_or("Automatic", crate::Engine::label),
                Menu::Engine,
                view,
                cx,
            )),
    )
}

pub(super) fn settings(view: &MediaApp, cx: &Context<MediaApp>) -> Stateful<Div> {
    let palette = view.palette();
    div()
        .id("settings-scroll")
        .pt(px(36.0))
        .pb(px(24.0))
        .min_h(px(0.0))
        .flex_1()
        .overflow_y_scroll()
        .flex()
        .flex_col()
        .gap(px(28.0))
        .child(settings_libraries(view, cx))
        .child(settings_personalization(view, palette, cx))
        .child(settings_privacy(view, palette, cx))
        .child(settings_playback(view, palette, cx))
        .child(
            settings_group("About")
                .child(
                    settings_card(
                        view,
                        "about-player",
                        "Media Player",
                        "\u{e946}",
                        SettingsSection::About,
                        env!("CARGO_PKG_VERSION"),
                        cx,
                    )
                    .when(view.browser.settings.contains(&SettingsSection::About), |card| {
                        card.child(settings_detail(palette).child("Media Player Project"))
                    }),
                )
                .child(
                    ui_button("settings-bug-reports", "Bug reports", Command::BugReports, true, cx)
                        .child("Bug reports"),
                ),
        )
}

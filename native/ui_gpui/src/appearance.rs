#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use std::{fs, io, path::Path};
use media_player_client::windows_appearance::ContrastColors;

use gpui::{Background, Rgba, WindowAppearance, linear_color_stop, linear_gradient, rgb};
use windows::UI::ViewManagement::{UIColorType, UISettings};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Theme {
    Dark,
    Light,
    #[default]
    System,
}

impl Theme {
    pub const ALL: [Self; 3] = [Self::Light, Self::Dark, Self::System];
    pub fn label(self) -> &'static str {
        match self {
            Self::Dark => "Dark",
            Self::Light => "Light",
            Self::System => "Use system setting",
        }
    }
}

/// Applies to the text cues painted by this shell. Bitmap cues and captions
/// composed by another engine retain their original rendering.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum CaptionStyle {
    #[default]
    Default,
    HighContrast,
    Yellow,
    Large,
}

impl CaptionStyle {
    pub const ALL: [Self; 4] = [Self::Default, Self::HighContrast, Self::Yellow, Self::Large];

    fn key(self) -> &'static str {
        match self {
            Self::Default => "default",
            Self::HighContrast => "white",
            Self::Yellow => "yellow",
            Self::Large => "large",
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            Self::Default => "Default",
            Self::HighContrast => "White on black",
            Self::Yellow => "Yellow on black",
            Self::Large => "Large white on black",
        }
    }

    pub fn ink(self) -> u32 {
        if self == Self::Yellow {
            0xffff00
        } else {
            0xffffff
        }
    }

    pub fn backdrop(self) -> u32 {
        if self == Self::Default {
            0x000000cf
        } else {
            0x000000ff
        }
    }

    pub fn font_size(self, height: f32) -> f32 {
        let scale = if self == Self::Large { 1.35 } else { 1.0 };
        (height * 0.034).clamp(16.0, 46.0) * scale
    }
}

#[derive(Clone, Copy, Default, PartialEq, Eq)]
pub struct Appearance {
    pub captions: CaptionStyle,
    pub theme: Theme,
    pub system_accent: bool,
    system_light: bool,
    contrast: Option<ContrastColors>,
    accents: Option<(u32, u32)>,
}

impl Appearance {
    pub fn reduce_motion() -> bool {
        UISettings::new()
            .and_then(|settings| settings.AnimationsEnabled())
            .is_ok_and(|enabled| !enabled)
    }

    pub fn read(profile: Option<&Path>, window: WindowAppearance) -> Self {
        let mut value = Self::default();
        if let Some(profile) = profile {
            let userdata = profile.join("userdata");
            if let Ok(saved) = fs::read_to_string(userdata.join("caption-style.txt")) {
                value.captions = CaptionStyle::ALL
                    .into_iter()
                    .find(|style| style.key() == saved.trim())
                    .unwrap_or_default();
            }
            value.theme = match fs::read_to_string(userdata.join("theme.txt"))
                .ok()
                .as_deref()
                .map(str::trim)
            {
                Some("0") => Theme::Dark,
                Some("1") => Theme::Light,
                _ => Theme::System,
            };
            value.system_accent = fs::read_to_string(userdata.join("accent.txt"))
                .is_ok_and(|text| text.trim() == "1");
        }
        value.update_system(window);
        value
    }

    pub fn update_system(&mut self, window: WindowAppearance) {
        self.contrast = ContrastColors::read();
        self.system_light = matches!(
            window,
            WindowAppearance::Light | WindowAppearance::VibrantLight
        );
        self.accents = UISettings::new().ok().and_then(|settings| {
            let read = |shade| {
                settings.GetColorValue(shade).ok().map(|color| {
                    u32::from(color.R) << 16 | u32::from(color.G) << 8 | u32::from(color.B)
                })
            };
            Some((
                read(UIColorType::AccentDark1)?,
                read(UIColorType::AccentLight2)?,
            ))
        });
    }

    pub fn set_captions(&mut self, profile: Option<&Path>, style: CaptionStyle) -> io::Result<()> {
        write(profile, "caption-style.txt", style.key())?;
        self.captions = style;
        Ok(())
    }

    pub fn set_theme(&mut self, root: Option<&Path>, theme: Theme) -> io::Result<()> {
        write(
            root,
            "theme.txt",
            match theme {
                Theme::Dark => "0",
                Theme::Light => "1",
                Theme::System => "2",
            },
        )?;
        self.theme = theme;
        Ok(())
    }

    pub fn set_accent(&mut self, root: Option<&Path>, system: bool) -> io::Result<()> {
        write(root, "accent.txt", if system { "1" } else { "0" })?;
        self.system_accent = system;
        Ok(())
    }

    pub fn palette(self, playing: bool) -> Palette {
        if let Some(roles) = self.contrast {
            return roles.into();
        }
        let light = !playing
            && match self.theme {
                Theme::Dark => false,
                Theme::Light => true,
                Theme::System => self.system_light,
            };
        let system = self
            .system_accent
            .then_some(self.accents)
            .flatten()
            .map(|(a, b)| if light { a } else { b });
        let accent = system.unwrap_or(if light { 0xd0_3f0a } else { 0xff_8232 });
        let accent_ink = if light { 0xff_ffff } else { 0x18_1411 };
        if light {
            Palette {
                light,
                high_contrast: false,
                accent,
                accent_ink,
                system,
                text: 0x19_1b20,
                menu_text: 0x19_1b20,
                disabled_text: 0x58_5c65,
                muted: 0x58_5c65,
                content_start: 0xec_f1fa,
                content_end: 0xf6_f6f7,
                pane_start: 0xeb_eef5,
                pane_end: 0xe3_e7f4,
                chrome: 0xf1_f1f5,
                popup: 0xfa_fafb,
                surface: 0x00_000009,
                hover: 0x00_000012,
                border: 0x00_000025,
            }
        } else {
            Palette {
                light,
                high_contrast: false,
                accent,
                accent_ink,
                system,
                text: 0xff_ffff,
                menu_text: 0xff_ffff,
                disabled_text: 0xc6_c6c6,
                muted: 0xc6_c6c6,
                content_start: 0x2c_2e36,
                content_end: 0x2d_2e31,
                pane_start: 0x1a_212f,
                pane_end: 0x1a_2030,
                chrome: if playing { 0x15_1515 } else { 0x2c_2e34 },
                popup: 0x28_2828,
                surface: 0xff_ffff0e,
                hover: 0xff_ffff19,
                border: 0xff_ffff22,
            }
        }
    }
}

impl From<ContrastColors> for Palette {
    fn from(roles: ContrastColors) -> Self {
        let opaque = |color: u32| color << 8 | 0xff;
        let [_, r, g, b] = roles.window.to_be_bytes();
        Palette {
            light: u32::from(r) * 299 + u32::from(g) * 587 + u32::from(b) * 114 >= 128_000,
            high_contrast: true,
            accent: roles.highlight,
            accent_ink: roles.highlight_text,
            system: Some(roles.highlight),
            text: roles.window_text,
            menu_text: roles.menu_text,
            disabled_text: roles.disabled,
            muted: roles.window_text,
            content_start: roles.window,
            content_end: roles.window,
            pane_start: roles.window,
            pane_end: roles.window,
            chrome: roles.window,
            popup: roles.menu,
            surface: opaque(roles.button_face),
            hover: opaque(roles.highlight),
            border: opaque(roles.menu_text),
        }
    }
}

fn write(root: Option<&Path>, name: &str, value: &str) -> io::Result<()> {
    if let Some(root) = root {
        let userdata = root.join("userdata");
        fs::create_dir_all(&userdata)?;
        let temporary = userdata.join(format!("{name}.{}.tmp", std::process::id()));
        use std::io::Write;
        let mut output = fs::OpenOptions::new().write(true).create_new(true).open(&temporary)?;
        let saved = output.write_all(value.as_bytes()).and_then(|_| output.sync_all());
        drop(output);
        if let Err(error) = saved {
            let _ = fs::remove_file(&temporary);
            return Err(error);
        }
        if let Err(error) = fs::rename(&temporary, userdata.join(name)) {
            let _ = fs::remove_file(temporary);
            return Err(error);
        }
    }
    Ok(())
}

#[derive(Clone, Copy)]
pub struct Palette {
    pub light: bool,
    pub high_contrast: bool,
    pub accent: u32,
    pub accent_ink: u32,
    pub system: Option<u32>,
    pub text: u32,
    pub menu_text: u32,
    pub disabled_text: u32,
    pub muted: u32,
    pub content_start: u32,
    pub content_end: u32,
    pub pane_start: u32,
    pub pane_end: u32,
    pub chrome: u32,
    pub popup: u32,
    pub surface: u32,
    pub hover: u32,
    pub border: u32,
}

impl Palette {
    // Floating-point sRGB at the recording's 240-nit UI white. The samples
    // come from flat regions of 10-bit BT.2020/PQ, before preview conversion.
    // The renderer converts authored RGB to its active composition space.
    pub fn page_material(self) -> Background {
        if self.high_contrast {
            return rgb(self.content_start).into();
        }
        if self.light {
            return gradient(105.0, rgb(self.content_start), rgb(self.content_end));
        }
        gradient(
            90.0,
            tint(0.1707, 0.1792, 0.2122),
            tint(0.1756, 0.1801, 0.1927),
        )
    }

    pub fn navigation_material(self, lower: bool) -> Background {
        if self.high_contrast {
            return rgb(self.pane_start).into();
        }
        if self.light {
            let mid = rgb(0xe7_eaf5);
            return if lower {
                gradient(180.0, mid, rgb(self.pane_end))
            } else {
                gradient(180.0, rgb(self.pane_start), mid)
            };
        }
        let edge = tint(0.1020, 0.1274, 0.1865);
        let middle = tint(0.1027, 0.1229, 0.2098);
        if lower {
            gradient(180.0, middle, edge)
        } else {
            gradient(180.0, edge, middle)
        }
    }

    pub fn navigation_fill(self) -> Rgba {
        if self.light || self.high_contrast {
            gpui::rgba(self.hover)
        } else {
            tint(0.1603, 0.1791, 0.2238)
        }
    }
}

fn tint(r: f32, g: f32, b: f32) -> Rgba {
    Rgba { r, g, b, a: 1.0 }
}

fn gradient(degrees: f32, from: Rgba, to: Rgba) -> Background {
    linear_gradient(
        degrees,
        linear_color_stop(from, 0.0),
        linear_color_stop(to, 1.0),
    )
}

/// WCAG 2.1 relative luminance for a 24-bit sRGB hex color `0xRRGGBB`.
#[cfg(test)]
pub(crate) fn relative_luminance(rgb: u32) -> f64 {
    fn channel(byte: u32) -> f64 {
        let s = f64::from(byte & 0xff) / 255.0;
        if s <= 0.03928 {
            s / 12.92
        } else {
            ((s + 0.055) / 1.055).powf(2.4)
        }
    }
    0.2126 * channel(rgb >> 16) + 0.7152 * channel(rgb >> 8) + 0.0722 * channel(rgb)
}

/// WCAG 2.1 contrast ratio between two opaque 24-bit sRGB colors (range 1.0..=21.0).
#[cfg(test)]
pub(crate) fn contrast_ratio(fg: u32, bg: u32) -> f64 {
    let l1 = relative_luminance(fg);
    let l2 = relative_luminance(bg);
    let (lighter, darker) = if l1 >= l2 { (l1, l2) } else { (l2, l1) };
    (lighter + 0.05) / (darker + 0.05)
}

/// Convert a logical DIP dimension into rounded physical device pixels at `scale_factor`.
#[cfg(test)]
pub(crate) fn physical_pixels(dip: f32, scale_factor: f32) -> u32 {
    (dip.max(0.0) * scale_factor.max(0.5)).round() as u32
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn contrast_roles_override_theme_and_playback_colors() {
        let roles = ContrastColors {
            window: 0xe5e6e7,
            window_text: 0x010203,
            menu: 0x121314,
            menu_text: 0x232425,
            highlight: 0x343536,
            highlight_text: 0x454647,
            disabled: 0x565758,
            button_face: 0x676869,
        };
        let style = Appearance {
            theme: Theme::Dark,
            contrast: Some(roles),
            ..Appearance::default()
        };
        for playing in [false, true] {
            let palette = style.palette(playing);
            assert!(palette.high_contrast && palette.light);
            assert_eq!(palette.chrome, roles.window);
            assert_eq!(palette.text, roles.window_text);
            assert_eq!(palette.menu_text, roles.menu_text);
            assert_eq!(palette.popup, roles.menu);
            assert_eq!(palette.accent, roles.highlight);
            assert_eq!(palette.accent_ink, roles.highlight_text);
            assert_eq!(palette.disabled_text, roles.disabled);
            assert_eq!(palette.surface, 0x676869ff);
            assert_eq!(palette.hover, 0x343536ff);
            assert_eq!(palette.border, 0x232425ff);
        }
    }

    #[test]
    fn blocked_preferences_keep_the_last_applied_values() {
        let root = std::path::PathBuf::from(std::env::var_os("MEDIA_PLAYER_TEST_ROOT").unwrap())
            .join("not-a-profile");
        fs::write(&root, "occupied").unwrap();
        let mut style = Appearance::default();
        let before = style;
        assert!(style.set_theme(Some(&root), Theme::Light).is_err());
        assert!(style.set_accent(Some(&root), !before.system_accent).is_err());
        assert!(style.set_captions(Some(&root), CaptionStyle::ALL[1]).is_err());
        assert!(before == style);
        assert_eq!(fs::read_to_string(&root).unwrap(), "occupied");
    }

    #[test]
    fn dpi_scaling_at_125_150_and_200_percent_preserves_geometry_and_caption_bounds() {
        let scales = [1.0_f32, 1.25, 1.5, 2.0];
        let mut prev_title = 0u32;
        let mut prev_min_w = 0u32;
        let mut prev_min_h = 0u32;
        let mut prev_mini_w = 0u32;
        for scale in scales {
            let title_px = physical_pixels(crate::TITLE_HEIGHT, scale);
            let min_w_px = physical_pixels(390.0, scale);
            let min_h_px = physical_pixels(300.0, scale);
            let mini_w_px = physical_pixels(450.0, scale);
            assert!(title_px > prev_title);
            assert!(min_w_px > prev_min_w);
            assert!(min_h_px > prev_min_h);
            assert!(mini_w_px > prev_mini_w);
            prev_title = title_px;
            prev_min_w = min_w_px;
            prev_min_h = min_h_px;
            prev_mini_w = mini_w_px;

            // Caption sizing scales proportionally across 720p/1080p/2160p logical heights
            // and never collapses below minimum legible size or exceeds physical frame bounds.
            for physical_h in [720.0_f32, 1080.0, 2160.0] {
                let logical_h = physical_h / scale;
                let base_size = CaptionStyle::Default.font_size(logical_h);
                let large_size = CaptionStyle::Large.font_size(logical_h);
                assert!((16.0..=46.0).contains(&base_size));
                assert!(large_size > base_size);
                assert!(physical_pixels(large_size, scale) <= physical_h as u32 / 4);
            }
        }
        assert_eq!(physical_pixels(32.0, 1.25), 40);
        assert_eq!(physical_pixels(32.0, 1.5), 48);
        assert_eq!(physical_pixels(32.0, 2.0), 64);
    }

    #[test]
    fn dark_light_and_windows_high_contrast_themes_meet_wcag_contrast_ratios() {
        // Verify built-in Dark (library + playback) and Light palettes meet WCAG AA (>= 4.5:1)
        // for primary text, menu text, muted text, and button accent ink.
        for (theme, playing) in [
            (Theme::Dark, false),
            (Theme::Dark, true),
            (Theme::Light, false),
        ] {
            let style = Appearance {
                theme,
                ..Appearance::default()
            };
            let p = style.palette(playing);
            assert!(
                contrast_ratio(p.text, p.chrome) >= 4.5,
                "theme={theme:?} playing={playing} text/chrome contrast too low"
            );
            assert!(
                contrast_ratio(p.menu_text, p.popup) >= 4.5,
                "theme={theme:?} playing={playing} menu_text/popup contrast too low"
            );
            assert!(
                contrast_ratio(p.muted, p.chrome) >= 4.5,
                "theme={theme:?} playing={playing} muted/chrome contrast too low"
            );
            assert!(
                contrast_ratio(p.accent_ink, p.accent) >= 4.5,
                "theme={theme:?} playing={playing} accent_ink/accent contrast too low"
            );
        }

        // Verify all 4 Windows 11 High-Contrast system themes (Aquatic, Desert, Dusk, Night Sky).
        let windows_hc_presets = [
            (
                "Aquatic",
                ContrastColors {
                    window: 0x202020,
                    window_text: 0xffffff,
                    menu: 0x202020,
                    menu_text: 0xffffff,
                    highlight: 0x8ee3f0,
                    highlight_text: 0x263b50,
                    disabled: 0x3ff23f,
                    button_face: 0x202020,
                },
            ),
            (
                "Desert",
                ContrastColors {
                    window: 0xfffaef,
                    window_text: 0x3d3d3d,
                    menu: 0xfffaef,
                    menu_text: 0x3d3d3d,
                    highlight: 0x903909,
                    highlight_text: 0xfff5e3,
                    disabled: 0x676767,
                    button_face: 0xfffaef,
                },
            ),
            (
                "Dusk",
                ContrastColors {
                    window: 0x2d3236,
                    window_text: 0xffffff,
                    menu: 0x2d3236,
                    menu_text: 0xffffff,
                    highlight: 0xa1bfde,
                    highlight_text: 0x212d3b,
                    disabled: 0xa6a6a6,
                    button_face: 0x2d3236,
                },
            ),
            (
                "Night Sky",
                ContrastColors {
                    window: 0x000000,
                    window_text: 0xffffff,
                    menu: 0x000000,
                    menu_text: 0xffffff,
                    highlight: 0xd6b4fd,
                    highlight_text: 0x2b2b2b,
                    disabled: 0x3ff23f,
                    button_face: 0x000000,
                },
            ),
        ];

        for (name, roles) in windows_hc_presets {
            let style = Appearance {
                theme: Theme::Dark,
                contrast: Some(roles),
                ..Appearance::default()
            };
            for playing in [false, true] {
                let p = style.palette(playing);
                assert!(p.high_contrast, "{name} must set high_contrast");
                assert!(
                    contrast_ratio(p.text, p.chrome) >= 7.0,
                    "{name} text/chrome contrast < 7.0 (WCAG AAA)"
                );
                assert!(
                    contrast_ratio(p.menu_text, p.popup) >= 7.0,
                    "{name} menu_text/popup contrast < 7.0 (WCAG AAA)"
                );
                assert!(
                    contrast_ratio(p.accent_ink, p.accent) >= 4.5,
                    "{name} accent_ink/accent contrast < 4.5"
                );
            }
        }

        // Caption styles must also guarantee strong contrast over their solid/dark backdrops.
        for caption in CaptionStyle::ALL {
            assert!(contrast_ratio(caption.ink(), 0x000000) >= 15.0);
        }
    }
}

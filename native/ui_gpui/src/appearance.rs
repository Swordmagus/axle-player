use std::{fs, io, path::Path};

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
            return roles.palette();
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

#[derive(Clone, Copy, PartialEq, Eq)]
struct ContrastColors {
    window: u32,
    window_text: u32,
    menu: u32,
    menu_text: u32,
    highlight: u32,
    highlight_text: u32,
    disabled: u32,
    button_face: u32,
}

impl ContrastColors {
    fn read() -> Option<Self> {
        #[repr(C)]
        struct HighContrast {
            size: u32,
            flags: u32,
            scheme: *mut u16,
        }
        #[link(name = "user32")]
        unsafe extern "system" {
            fn SystemParametersInfoW(
                action: u32,
                size: u32,
                data: *mut std::ffi::c_void,
                flags: u32,
            ) -> i32;
            fn GetSysColor(index: i32) -> u32;
        }
        let size = size_of::<HighContrast>() as u32;
        let mut contrast = HighContrast {
            size,
            flags: 0,
            scheme: std::ptr::null_mut(),
        };
        // SPI_GETHIGHCONTRAST, HCF_HIGHCONTRASTON. Re-read on Windows color notifications.
        if unsafe { SystemParametersInfoW(0x0042, size, (&raw mut contrast).cast(), 0) } == 0
            || contrast.flags & 1 == 0
        {
            return None;
        }
        let color = |index| {
            let [r, g, b, _] = unsafe { GetSysColor(index) }.to_le_bytes();
            u32::from_be_bytes([0, r, g, b])
        };
        Some(Self {
            window: color(5),
            window_text: color(8),
            menu: color(4),
            menu_text: color(7),
            highlight: color(13),
            highlight_text: color(14),
            disabled: color(17),
            button_face: color(15),
        })
    }

    fn palette(self) -> Palette {
        let opaque = |color: u32| color << 8 | 0xff;
        let [_, r, g, b] = self.window.to_be_bytes();
        Palette {
            light: u32::from(r) * 299 + u32::from(g) * 587 + u32::from(b) * 114 >= 128_000,
            high_contrast: true,
            accent: self.highlight,
            accent_ink: self.highlight_text,
            system: Some(self.highlight),
            text: self.window_text,
            menu_text: self.menu_text,
            disabled_text: self.disabled,
            muted: self.window_text,
            content_start: self.window,
            content_end: self.window,
            pane_start: self.window,
            pane_end: self.window,
            chrome: self.window,
            popup: self.menu,
            surface: opaque(self.button_face),
            hover: opaque(self.highlight),
            border: opaque(self.menu_text),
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

#[cfg(test)]
mod tests {
    use super::*;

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
}

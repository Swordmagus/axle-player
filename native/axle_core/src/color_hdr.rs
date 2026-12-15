//! HDR, Dolby Vision, and Color Standards specification with cross-platform
//! display color management abstractions (Windows DXGI 1.6 / WDDM, Linux
//! Wayland `wp_color_management_v1` / DRM-KMS, and macOS `CAMetalLayer` EDR).
#![forbid(unsafe_code)]

/// Host operating system family for cross-platform display & routing policy.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum PlatformOs {
    #[default]
    Windows,
    Linux,
    MacOs,
}

impl PlatformOs {
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Windows => "windows",
            Self::Linux => "linux",
            Self::MacOs => "macos",
        }
    }

    pub const fn current() -> Self {
        if cfg!(target_os = "windows") {
            Self::Windows
        } else if cfg!(target_os = "macos") {
            Self::MacOs
        } else {
            Self::Linux
        }
    }
}

/// CIE 1931 xy chromaticity coordinate.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ChromaticityPoint {
    pub x: f32,
    pub y: f32,
}

impl ChromaticityPoint {
    pub const D65_WHITE: Self = Self { x: 0.3127, y: 0.3290 };

    pub fn is_valid(self) -> bool {
        self.x.is_finite()
            && self.y.is_finite()
            && (0.0..=1.0).contains(&self.x)
            && (0.0..=1.0).contains(&self.y)
            && self.x + self.y <= 1.0001
    }

    /// Encode into SMPTE ST 2086 / CTA-861.3 0.00002-unit unsigned 16-bit integer.
    pub fn to_st2086_u16(self) -> (u16, u16) {
        let enc = |v: f32| -> u16 {
            if !v.is_finite() || v <= 0.0 {
                0
            } else {
                (f64::from(v) * 50_000.0).round().clamp(0.0, 50_000.0) as u16
            }
        };
        (enc(self.x), enc(self.y))
    }
}

/// Standardized color primary sets.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum ColorPrimaries {
    #[default]
    Unknown,
    /// ITU-R BT.709 / sRGB.
    Bt709,
    /// SMPTE RP 432-2 / Apple Display P3 (D65).
    DisplayP3,
    /// DCI-P3 theater white point.
    DciP3,
    /// ITU-R BT.2020 / BT.2100 wide color gamut.
    Bt2020,
    /// ITU-R BT.601 (525-line NTSC).
    Bt601Ntsc,
    /// ITU-R BT.601 (625-line PAL).
    Bt601Pal,
}

impl ColorPrimaries {
    pub fn parse_label(label: &str) -> Self {
        let trimmed = label.trim();
        if trimmed.eq_ignore_ascii_case("BT.2020")
            || trimmed.eq_ignore_ascii_case("bt2020")
            || trimmed.eq_ignore_ascii_case("rec2020")
        {
            Self::Bt2020
        } else if trimmed.eq_ignore_ascii_case("Display P3")
            || trimmed.eq_ignore_ascii_case("display-p3")
            || trimmed.eq_ignore_ascii_case("P3-D65")
        {
            Self::DisplayP3
        } else if trimmed.eq_ignore_ascii_case("DCI P3")
            || trimmed.eq_ignore_ascii_case("DCI-P3")
            || trimmed.eq_ignore_ascii_case("SMPTE 431")
        {
            Self::DciP3
        } else if trimmed.eq_ignore_ascii_case("BT.709")
            || trimmed.eq_ignore_ascii_case("bt709")
            || trimmed.eq_ignore_ascii_case("sRGB")
        {
            Self::Bt709
        } else if trimmed.eq_ignore_ascii_case("BT.601 NTSC")
            || trimmed.eq_ignore_ascii_case("smpte170m")
        {
            Self::Bt601Ntsc
        } else if trimmed.eq_ignore_ascii_case("BT.601 PAL")
            || trimmed.eq_ignore_ascii_case("bt470bg")
        {
            Self::Bt601Pal
        } else {
            Self::Unknown
        }
    }

    pub const fn label(self) -> &'static str {
        match self {
            Self::Unknown => "Unknown",
            Self::Bt709 => "BT.709",
            Self::DisplayP3 => "Display P3",
            Self::DciP3 => "DCI-P3",
            Self::Bt2020 => "BT.2020",
            Self::Bt601Ntsc => "BT.601 NTSC",
            Self::Bt601Pal => "BT.601 PAL",
        }
    }

    /// Standard CIE 1931 chromaticities `(red, green, blue, white_point)`.
    pub const fn chromaticities(
        self,
    ) -> Option<(
        ChromaticityPoint,
        ChromaticityPoint,
        ChromaticityPoint,
        ChromaticityPoint,
    )> {
        match self {
            Self::Bt709 => Some((
                ChromaticityPoint { x: 0.640, y: 0.330 },
                ChromaticityPoint { x: 0.300, y: 0.600 },
                ChromaticityPoint { x: 0.150, y: 0.060 },
                ChromaticityPoint::D65_WHITE,
            )),
            Self::DisplayP3 => Some((
                ChromaticityPoint { x: 0.680, y: 0.320 },
                ChromaticityPoint { x: 0.265, y: 0.690 },
                ChromaticityPoint { x: 0.150, y: 0.060 },
                ChromaticityPoint::D65_WHITE,
            )),
            Self::DciP3 => Some((
                ChromaticityPoint { x: 0.680, y: 0.320 },
                ChromaticityPoint { x: 0.265, y: 0.690 },
                ChromaticityPoint { x: 0.150, y: 0.060 },
                ChromaticityPoint { x: 0.314, y: 0.351 },
            )),
            Self::Bt2020 => Some((
                ChromaticityPoint { x: 0.708, y: 0.292 },
                ChromaticityPoint { x: 0.170, y: 0.797 },
                ChromaticityPoint { x: 0.131, y: 0.046 },
                ChromaticityPoint::D65_WHITE,
            )),
            Self::Bt601Ntsc => Some((
                ChromaticityPoint { x: 0.630, y: 0.340 },
                ChromaticityPoint { x: 0.310, y: 0.595 },
                ChromaticityPoint { x: 0.155, y: 0.070 },
                ChromaticityPoint::D65_WHITE,
            )),
            Self::Bt601Pal => Some((
                ChromaticityPoint { x: 0.640, y: 0.330 },
                ChromaticityPoint { x: 0.290, y: 0.600 },
                ChromaticityPoint { x: 0.150, y: 0.060 },
                ChromaticityPoint::D65_WHITE,
            )),
            Self::Unknown => None,
        }
    }
}

/// Electro-optical transfer function (EOTF / OETF) standards.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum TransferCharacteristics {
    #[default]
    Unknown,
    /// SDR gamma 2.2 / ITU-R BT.709 / BT.1886 / sRGB.
    SdrGamma22,
    /// SMPTE ST 2084 Perceptual Quantizer (PQ, absolute up to 10,000 nits).
    PqSt2084,
    /// ARIB STD-B67 Hybrid Log-Gamma (HLG, scene-referred).
    HlgAribStdB67,
    /// Windows scRGB extended linear (1.0 = 80 nits SDR reference).
    ScRgbLinear,
    /// Dolby Vision Profile 5 proprietary IPTPQc2 shaping.
    DolbyVisionIpt,
}

impl TransferCharacteristics {
    pub fn parse_label(label: &str) -> Self {
        let trimmed = label.trim();
        if trimmed.eq_ignore_ascii_case("PQ")
            || trimmed.eq_ignore_ascii_case("SMPTE ST 2084")
            || trimmed.eq_ignore_ascii_case("smpte2084")
        {
            Self::PqSt2084
        } else if trimmed.eq_ignore_ascii_case("HLG")
            || trimmed.eq_ignore_ascii_case("ARIB STD-B67")
            || trimmed.eq_ignore_ascii_case("arib-std-b67")
        {
            Self::HlgAribStdB67
        } else if trimmed.eq_ignore_ascii_case("BT.709")
            || trimmed.eq_ignore_ascii_case("sRGB")
            || trimmed.eq_ignore_ascii_case("SDR")
            || trimmed.eq_ignore_ascii_case("Gamma 2.2")
        {
            Self::SdrGamma22
        } else if trimmed.eq_ignore_ascii_case("scRGB") || trimmed.eq_ignore_ascii_case("linear") {
            Self::ScRgbLinear
        } else {
            Self::Unknown
        }
    }

    pub const fn is_hdr(self) -> bool {
        matches!(
            self,
            Self::PqSt2084 | Self::HlgAribStdB67 | Self::ScRgbLinear | Self::DolbyVisionIpt
        )
    }

    pub const fn label(self) -> &'static str {
        match self {
            Self::Unknown => "Unknown",
            Self::SdrGamma22 => "BT.709 / Gamma 2.2",
            Self::PqSt2084 => "SMPTE ST 2084 (PQ)",
            Self::HlgAribStdB67 => "ARIB STD-B67 (HLG)",
            Self::ScRgbLinear => "scRGB Linear",
            Self::DolbyVisionIpt => "Dolby Vision IPTPQc2",
        }
    }
}

/// Dolby Vision backward-compatible base layer classification.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum DolbyVisionBaseLayer {
    /// No declared backward-compatible SDR/HDR10/HLG base (e.g., Profile 5 IPTPQc2).
    #[default]
    NoneOrUnconfirmed,
    /// HDR10 (SMPTE ST 2084 PQ + BT.2020) compatible base (Profile 7 / 8.1).
    Hdr10,
    /// SDR (BT.709) compatible base (Profile 8.2).
    Sdr,
    /// HLG (ARIB STD-B67) compatible base (Profile 8.4).
    Hlg,
}

/// Dolby Vision profile taxonomy.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum DolbyVisionProfile {
    #[default]
    Unknown,
    /// Profile 5: single-layer HEVC IPTPQc2, no HDR10/SDR fallback base.
    Profile5,
    /// Profile 7 MEL: dual-layer UHD Blu-ray, HDR10 base + Minimal Enhancement Layer.
    Profile7Mel,
    /// Profile 7 FEL: dual-layer UHD Blu-ray, HDR10 base + Full Enhancement Layer.
    Profile7Fel,
    /// Profile 8.1: single-layer HEVC with HDR10-compatible base + RPU.
    Profile8_1,
    /// Profile 8.2: single-layer HEVC with SDR-compatible base + RPU.
    Profile8_2,
    /// Profile 8.4: single-layer HEVC with HLG-compatible base + RPU (e.g., mobile HDR).
    Profile8_4,
}

impl DolbyVisionProfile {
    /// Parse a MediaInfo / ISO BMFF / Matroska Dolby Vision profile string
    /// (e.g. `"dvhe.05"`, `"dvhe.07.06"`, `"dvhe.08"`, `"Profile 8.1"`).
    pub fn parse(profile_str: &str, base: DolbyVisionBaseLayer) -> Self {
        let mut saw_p5 = false;
        let mut saw_p7 = false;
        let mut saw_fel = false;
        let mut saw_p8 = false;
        let mut saw_p81 = false;
        let mut saw_p82 = false;
        let mut saw_p84 = false;

        for raw in profile_str.split('/') {
            let p = raw.trim();
            if p.is_empty() {
                continue;
            }
            let lower_eq = |s: &str| p.eq_ignore_ascii_case(s);
            let starts = |prefix: &str| {
                p.len() >= prefix.len() && p[..prefix.len()].eq_ignore_ascii_case(prefix)
            };
            if starts("dvhe.05") || starts("dvh1.05") || lower_eq("Profile 5") || lower_eq("5") {
                saw_p5 = true;
            } else if starts("dvhe.07") || starts("dvh1.07") || starts("Profile 7") || lower_eq("7")
            {
                saw_p7 = true;
                if p.to_ascii_lowercase().contains("fel") {
                    saw_fel = true;
                }
            } else if lower_eq("Profile 8.1") || lower_eq("8.1") {
                saw_p81 = true;
            } else if lower_eq("Profile 8.2") || lower_eq("8.2") {
                saw_p82 = true;
            } else if lower_eq("Profile 8.4") || lower_eq("8.4") {
                saw_p84 = true;
            } else if starts("dvhe.08")
                || starts("dvh1.08")
                || starts("dav1.10")
                || starts("Profile 8")
                || lower_eq("8")
            {
                saw_p8 = true;
            }
        }

        // Profile 5 never has a backward-compatible base; prioritize it if present.
        if saw_p5 {
            return Self::Profile5;
        }
        if saw_p7 {
            return if saw_fel {
                Self::Profile7Fel
            } else {
                Self::Profile7Mel
            };
        }
        if saw_p81 {
            return Self::Profile8_1;
        }
        if saw_p82 {
            return Self::Profile8_2;
        }
        if saw_p84 {
            return Self::Profile8_4;
        }
        if saw_p8 {
            return match base {
                DolbyVisionBaseLayer::Hdr10 => Self::Profile8_1,
                DolbyVisionBaseLayer::Sdr => Self::Profile8_2,
                DolbyVisionBaseLayer::Hlg => Self::Profile8_4,
                DolbyVisionBaseLayer::NoneOrUnconfirmed => Self::Unknown,
            };
        }
        Self::Unknown
    }

    pub const fn label(self) -> &'static str {
        match self {
            Self::Unknown => "Dolby Vision (unclassified)",
            Self::Profile5 => "Dolby Vision Profile 5 (IPTPQc2)",
            Self::Profile7Mel => "Dolby Vision Profile 7 (MEL, HDR10 base)",
            Self::Profile7Fel => "Dolby Vision Profile 7 (FEL, HDR10 base)",
            Self::Profile8_1 => "Dolby Vision Profile 8.1 (HDR10 base)",
            Self::Profile8_2 => "Dolby Vision Profile 8.2 (SDR base)",
            Self::Profile8_4 => "Dolby Vision Profile 8.4 (HLG base)",
        }
    }

    pub const fn requires_dovi_reshaping(self) -> bool {
        matches!(self, Self::Profile5)
    }
}

/// Canonical dynamic range format of a video stream.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum HdrFormat {
    #[default]
    Sdr,
    /// Static HDR10 (SMPTE ST 2084 PQ + BT.2020 + ST 2086 / MaxCLL).
    Hdr10,
    /// Dynamic HDR10+ (SMPTE ST 2094-40 over HDR10).
    Hdr10Plus,
    /// Hybrid Log-Gamma (ARIB STD-B67).
    Hlg,
    /// PQ transfer signalled without full BT.2020 / HDR10 metadata confirmation.
    PqOnly,
    /// Dolby Vision with resolved profile and compatible base layer.
    DolbyVision {
        profile: DolbyVisionProfile,
        base: DolbyVisionBaseLayer,
        hdr10_plus_companion: bool,
    },
}

impl HdrFormat {
    pub const fn is_hdr(self) -> bool {
        !matches!(self, Self::Sdr)
    }

    pub const fn is_dolby_vision(self) -> bool {
        matches!(self, Self::DolbyVision { .. })
    }

    pub const fn has_dynamic_metadata(self) -> bool {
        matches!(self, Self::Hdr10Plus | Self::DolbyVision { .. })
    }

    pub const fn label(self) -> &'static str {
        match self {
            Self::Sdr => "SDR",
            Self::Hdr10 => "HDR10 (ST 2084 PQ)",
            Self::Hdr10Plus => "HDR10+ (ST 2094-40)",
            Self::Hlg => "HLG (ARIB STD-B67)",
            Self::PqOnly => "HDR PQ (ST 2084)",
            Self::DolbyVision { profile, .. } => profile.label(),
        }
    }
}

/// SMPTE ST 2086 Mastering Display Color Volume metadata.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct MasteringDisplayVolume {
    pub green: ChromaticityPoint,
    pub blue: ChromaticityPoint,
    pub red: ChromaticityPoint,
    pub white_point: ChromaticityPoint,
    pub min_luminance_nits: f32,
    pub max_luminance_nits: f32,
}

impl MasteringDisplayVolume {
    /// Standard 1000-nit Display P3 D65 mastering volume.
    pub const P3_D65_1000_NITS: Self = Self {
        red: ChromaticityPoint { x: 0.680, y: 0.320 },
        green: ChromaticityPoint { x: 0.265, y: 0.690 },
        blue: ChromaticityPoint { x: 0.150, y: 0.060 },
        white_point: ChromaticityPoint::D65_WHITE,
        min_luminance_nits: 0.0001,
        max_luminance_nits: 1000.0,
    };

    pub fn is_valid(&self) -> bool {
        self.green.is_valid()
            && self.blue.is_valid()
            && self.red.is_valid()
            && self.white_point.is_valid()
            && self.min_luminance_nits.is_finite()
            && self.max_luminance_nits.is_finite()
            && self.min_luminance_nits >= 0.0
            && self.max_luminance_nits > self.min_luminance_nits
            && self.max_luminance_nits <= 10_000.0
    }
}

/// CTA-861.3 Content Light Level information (`MaxCLL` / `MaxFALL`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ContentLightLevel {
    pub max_cll_nits: u16,
    pub max_fall_nits: u16,
}

impl ContentLightLevel {
    pub const fn is_declared(self) -> bool {
        self.max_cll_nits > 0 && self.max_cll_nits <= 10_000 && self.max_fall_nits <= self.max_cll_nits
    }
}

/// SDR paper-white reference luminance (Windows `DISPLAYCONFIG_SDR_WHITE_LEVEL`
/// / scRGB 80-nit reference scaling).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SdrWhiteLevel {
    pub nits: f32,
}

impl Default for SdrWhiteLevel {
    fn default() -> Self {
        Self { nits: Self::SCRGB_REFERENCE_NITS }
    }
}

impl SdrWhiteLevel {
    /// Windows scRGB / sRGB linear reference white luminance (80 cd/m²).
    pub const SCRGB_REFERENCE_NITS: f32 = 80.0;
    /// Common Windows HDR desktop slider default (200–240 nits).
    pub const TYPICAL_DESKTOP_NITS: f32 = 200.0;

    /// Construct from Windows `DISPLAYCONFIG_SDR_WHITE_LEVEL::SDRWhiteLevel`.
    /// Windows encodes white level in increments of 1000 = 80 nits (range 1000..=6000).
    pub fn from_windows_sdr_white_level(raw: u32) -> Self {
        let clamped = raw.clamp(1000, 6000);
        Self {
            nits: (clamped as f32) * (Self::SCRGB_REFERENCE_NITS / 1000.0),
        }
    }

    pub fn from_nits(nits: f32) -> Self {
        let valid = if nits.is_finite() {
            nits.clamp(80.0, 480.0)
        } else {
            Self::SCRGB_REFERENCE_NITS
        };
        Self { nits: valid }
    }

    /// Linear multiplier relative to the 80-nit scRGB reference (`1.0` at 80 nits,
    /// `2.5` at 200 nits, `3.0` at 240 nits).
    pub fn scrgb_scale(self) -> f32 {
        self.nits / Self::SCRGB_REFERENCE_NITS
    }
}

// SMPTE ST 2084 PQ constants.
const PQ_M1: f64 = 2610.0 / 16384.0;
const PQ_M2: f64 = 2523.0 / 32.0;
const PQ_C1: f64 = 3424.0 / 4096.0;
const PQ_C2: f64 = 2413.0 / 128.0;
const PQ_C3: f64 = 2392.0 / 128.0;

/// SMPTE ST 2084 inverse EOTF (OETF): absolute luminance in nits (`0..=10000`) -> PQ code `[0, 1]`.
pub fn pq_code_value_for_nits(nits: f64) -> f64 {
    if !nits.is_finite() || nits <= 0.0 {
        return 0.0;
    }
    let y = (nits / 10_000.0).clamp(0.0, 1.0);
    let ym1 = y.powf(PQ_M1);
    ((PQ_C1 + PQ_C2 * ym1) / (1.0 + PQ_C3 * ym1)).powf(PQ_M2)
}

/// SMPTE ST 2084 EOTF: PQ code `[0, 1]` -> absolute display luminance in nits (`0..=10000`).
pub fn pq_nits_for_code_value(e_prime: f64) -> f64 {
    if !e_prime.is_finite() || e_prime <= 0.0 {
        return 0.0;
    }
    let e = e_prime.clamp(0.0, 1.0);
    let em2 = e.powf(1.0 / PQ_M2);
    let num = (em2 - PQ_C1).max(0.0);
    let den = (PQ_C2 - PQ_C3 * em2).max(1e-12);
    (num / den).powf(1.0 / PQ_M1) * 10_000.0
}

/// ARIB STD-B67 HLG OETF: normalized scene linear luminance `[0, 1]` -> HLG signal `[0, 1]`.
pub fn hlg_oetf(scene_linear: f64) -> f64 {
    const A: f64 = 0.17883277;
    const B: f64 = 0.28466892; // 1.0 - 4.0 * a
    const C: f64 = 0.55991073; // 0.5 - a * ln(4.0 * a)
    if !scene_linear.is_finite() || scene_linear <= 0.0 {
        return 0.0;
    }
    let e = scene_linear.clamp(0.0, 1.0);
    if e <= 1.0 / 12.0 {
        (3.0 * e).sqrt()
    } else {
        A * (12.0 * e - B).ln() + C
    }
}

/// Pixel format selected for the UI / presentation composition surface.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum SurfacePixelFormat {
    /// 8-bit sRGB / BT.709 (4 B/px — low VRAM & shared RAM on Home/Library/SDR).
    #[default]
    Bgra8Unorm,
    /// 10-bit PQ HDR10 (4 B/px — native 10-bit PQ without FP16 memory doubling).
    Rgb10A2Unorm,
    /// 16-bit floating-point linear scRGB / EDR (8 B/px — only when required).
    Rgba16Float,
}

impl SurfacePixelFormat {
    pub const fn bytes_per_pixel(self) -> usize {
        match self {
            Self::Bgra8Unorm | Self::Rgb10A2Unorm => 4,
            Self::Rgba16Float => 8,
        }
    }
}

/// Observed display output color state across platforms.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub enum DisplayColorMode {
    #[default]
    Unknown,
    Sdr {
        primaries: ColorPrimaries,
        bit_depth: u8,
        sdr_white: SdrWhiteLevel,
    },
    HdrPq {
        primaries: ColorPrimaries,
        bit_depth: u8,
        max_luminance_nits: f32,
        min_luminance_nits: f32,
        sdr_white: SdrWhiteLevel,
    },
    HdrExtendedDynamicRange {
        primaries: ColorPrimaries,
        bit_depth: u8,
        max_edr_headroom: f32,
    },
}

impl DisplayColorMode {
    pub const fn is_hdr_active(self) -> bool {
        matches!(self, Self::HdrPq { .. } | Self::HdrExtendedDynamicRange { .. })
    }

    pub const fn is_sdr(self) -> bool {
        matches!(self, Self::Sdr { .. })
    }
}

/// Cross-platform composition surface & color-management plan.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct DisplaySurfacePlan {
    pub format: SurfacePixelFormat,
    pub transfer: TransferCharacteristics,
    pub primaries: ColorPrimaries,
    pub tone_map_to_sdr: bool,
    pub apply_dovi_rpu: bool,
    pub hdr10_plus_dynamic: bool,
    pub sdr_white_scale: f32,
    pub notes: &'static str,
}

/// Cross-platform display color-management abstraction (`BUG-055`).
pub trait DisplayColorBackend {
    fn platform(&self) -> PlatformOs;
    fn protocol_name(&self) -> &'static str;
    fn display_mode(&self) -> DisplayColorMode;
    fn supports_hdr_passthrough(&self) -> bool;
    fn supports_native_dolby_vision_signaling(&self) -> bool;
    fn plan_surface(&self, video_hdr: HdrFormat, video_active: bool) -> DisplaySurfacePlan;
}

/// Windows DXGI 1.6 / WDDM / DirectComposition display color adapter descriptor.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct WindowsDxgiDisplayBackend {
    pub dxgi_color_space: Option<i32>,
    pub bits_per_color: Option<u8>,
    pub hdr_supported: Option<bool>,
    pub hdr_active: Option<bool>,
    pub max_luminance_nits: f32,
    pub min_luminance_nits: f32,
    pub sdr_white: SdrWhiteLevel,
    pub prefer_10bit_pq_surface: bool,
}

impl WindowsDxgiDisplayBackend {
    pub const DXGI_RGB_FULL_G22_P709: i32 = 0;
    pub const DXGI_RGB_STUDIO_G22_P709: i32 = 2;
    pub const DXGI_RGB_FULL_G2084_P2020: i32 = 12;

    pub fn from_windows_report(
        space: Option<i32>,
        bits: Option<u8>,
        hdr_supported: Option<bool>,
        hdr_active: Option<bool>,
        sdr_white: SdrWhiteLevel,
    ) -> Self {
        Self {
            dxgi_color_space: space,
            bits_per_color: bits,
            hdr_supported,
            hdr_active,
            max_luminance_nits: 1000.0,
            min_luminance_nits: 0.01,
            sdr_white,
            prefer_10bit_pq_surface: true,
        }
    }

    pub fn is_pq10_active(&self) -> bool {
        self.hdr_active == Some(true)
            && self.hdr_supported != Some(false)
            && self.dxgi_color_space == Some(Self::DXGI_RGB_FULL_G2084_P2020)
            && matches!(self.bits_per_color, Some(10 | 12 | 16))
    }

    pub fn is_sdr_709(&self) -> bool {
        self.hdr_active == Some(false)
            && matches!(
                self.dxgi_color_space,
                Some(Self::DXGI_RGB_FULL_G22_P709 | Self::DXGI_RGB_STUDIO_G22_P709)
            )
    }
}

impl DisplayColorBackend for WindowsDxgiDisplayBackend {
    fn platform(&self) -> PlatformOs {
        PlatformOs::Windows
    }

    fn protocol_name(&self) -> &'static str {
        "DXGI 1.6 / WDDM / DirectComposition"
    }

    fn display_mode(&self) -> DisplayColorMode {
        if self.is_pq10_active() {
            DisplayColorMode::HdrPq {
                primaries: ColorPrimaries::Bt2020,
                bit_depth: self.bits_per_color.unwrap_or(10),
                max_luminance_nits: self.max_luminance_nits,
                min_luminance_nits: self.min_luminance_nits,
                sdr_white: self.sdr_white,
            }
        } else if self.is_sdr_709() {
            DisplayColorMode::Sdr {
                primaries: ColorPrimaries::Bt709,
                bit_depth: self.bits_per_color.unwrap_or(8),
                sdr_white: self.sdr_white,
            }
        } else {
            DisplayColorMode::Unknown
        }
    }

    fn supports_hdr_passthrough(&self) -> bool {
        self.is_pq10_active()
    }

    fn supports_native_dolby_vision_signaling(&self) -> bool {
        // Packaged DirectComposition swap chains do not emit native DV HDMI VSIF.
        false
    }

    fn plan_surface(&self, video_hdr: HdrFormat, video_active: bool) -> DisplaySurfacePlan {
        // Keep Home / Library / Audio / SDR at 8-bit BGRA8 (4 B/px) to prevent
        // FP16 scRGB VRAM & shared memory doubling (`BUG-041` / `BUG-042`).
        if !video_active || !video_hdr.is_hdr() {
            return DisplaySurfacePlan {
                format: SurfacePixelFormat::Bgra8Unorm,
                transfer: TransferCharacteristics::SdrGamma22,
                primaries: ColorPrimaries::Bt709,
                tone_map_to_sdr: false,
                apply_dovi_rpu: false,
                hdr10_plus_dynamic: false,
                sdr_white_scale: 1.0,
                notes: "8-bit BGRA8 SDR surface for low-VRAM UI and SDR playback",
            };
        }

        let apply_dovi_rpu = video_hdr.is_dolby_vision();
        let hdr10_plus_dynamic = matches!(
            video_hdr,
            HdrFormat::Hdr10Plus
                | HdrFormat::DolbyVision {
                    hdr10_plus_companion: true,
                    ..
                }
        );

        if self.is_pq10_active() {
            let (format, transfer) = if self.prefer_10bit_pq_surface {
                (SurfacePixelFormat::Rgb10A2Unorm, TransferCharacteristics::PqSt2084)
            } else {
                (SurfacePixelFormat::Rgba16Float, TransferCharacteristics::ScRgbLinear)
            };
            DisplaySurfacePlan {
                format,
                transfer,
                primaries: ColorPrimaries::Bt2020,
                tone_map_to_sdr: false,
                apply_dovi_rpu,
                hdr10_plus_dynamic,
                sdr_white_scale: self.sdr_white.scrgb_scale(),
                notes: "Windows DXGI 1.6 HDR output active; promoted surface for HDR video",
            }
        } else {
            DisplaySurfacePlan {
                format: SurfacePixelFormat::Bgra8Unorm,
                transfer: TransferCharacteristics::SdrGamma22,
                primaries: ColorPrimaries::Bt709,
                tone_map_to_sdr: true,
                apply_dovi_rpu,
                hdr10_plus_dynamic,
                sdr_white_scale: 1.0,
                notes: "SDR display active; tone-map HDR/DV to BT.709 on 8-bit BGRA8 surface",
            }
        }
    }
}

/// Linux display color-management protocol stack.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LinuxDisplayProtocol {
    /// Wayland `wp_color_management_v1` + `wp_image_description_v1`.
    WaylandColorManagementV1,
    /// Direct DRM/KMS connector `HDR_OUTPUT_METADATA` blob.
    DrmKmsHdrMetadata,
    /// Legacy X11 compositor fallback (SDR tone-mapped).
    X11SdrFallback,
}

/// Linux Wayland / DRM-KMS / X11 display color adapter descriptor.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct LinuxColorDisplayBackend {
    pub protocol: LinuxDisplayProtocol,
    pub hdr_output_active: bool,
    pub bit_depth: u8,
    pub max_luminance_nits: f32,
    pub sdr_white: SdrWhiteLevel,
}

impl DisplayColorBackend for LinuxColorDisplayBackend {
    fn platform(&self) -> PlatformOs {
        PlatformOs::Linux
    }

    fn protocol_name(&self) -> &'static str {
        match self.protocol {
            LinuxDisplayProtocol::WaylandColorManagementV1 => "Wayland wp_color_management_v1",
            LinuxDisplayProtocol::DrmKmsHdrMetadata => "Linux DRM/KMS HDR_OUTPUT_METADATA",
            LinuxDisplayProtocol::X11SdrFallback => "Linux X11 SDR fallback",
        }
    }

    fn display_mode(&self) -> DisplayColorMode {
        if self.supports_hdr_passthrough() {
            DisplayColorMode::HdrPq {
                primaries: ColorPrimaries::Bt2020,
                bit_depth: self.bit_depth.max(10),
                max_luminance_nits: self.max_luminance_nits,
                min_luminance_nits: 0.005,
                sdr_white: self.sdr_white,
            }
        } else {
            DisplayColorMode::Sdr {
                primaries: ColorPrimaries::Bt709,
                bit_depth: self.bit_depth.max(8),
                sdr_white: self.sdr_white,
            }
        }
    }

    fn supports_hdr_passthrough(&self) -> bool {
        self.hdr_output_active
            && matches!(
                self.protocol,
                LinuxDisplayProtocol::WaylandColorManagementV1
                    | LinuxDisplayProtocol::DrmKmsHdrMetadata
            )
            && self.bit_depth >= 10
    }

    fn supports_native_dolby_vision_signaling(&self) -> bool {
        false
    }

    fn plan_surface(&self, video_hdr: HdrFormat, video_active: bool) -> DisplaySurfacePlan {
        if !video_active || !video_hdr.is_hdr() {
            return DisplaySurfacePlan {
                format: SurfacePixelFormat::Bgra8Unorm,
                transfer: TransferCharacteristics::SdrGamma22,
                primaries: ColorPrimaries::Bt709,
                tone_map_to_sdr: false,
                apply_dovi_rpu: false,
                hdr10_plus_dynamic: false,
                sdr_white_scale: 1.0,
                notes: "Linux 8-bit SDR surface",
            };
        }
        let apply_dovi_rpu = video_hdr.is_dolby_vision();
        let hdr10_plus_dynamic = matches!(
            video_hdr,
            HdrFormat::Hdr10Plus
                | HdrFormat::DolbyVision {
                    hdr10_plus_companion: true,
                    ..
                }
        );
        if self.supports_hdr_passthrough() {
            DisplaySurfacePlan {
                format: SurfacePixelFormat::Rgb10A2Unorm,
                transfer: TransferCharacteristics::PqSt2084,
                primaries: ColorPrimaries::Bt2020,
                tone_map_to_sdr: false,
                apply_dovi_rpu,
                hdr10_plus_dynamic,
                sdr_white_scale: self.sdr_white.scrgb_scale(),
                notes: "Linux Wayland/DRM-KMS 10-bit PQ HDR surface",
            }
        } else {
            DisplaySurfacePlan {
                format: SurfacePixelFormat::Bgra8Unorm,
                transfer: TransferCharacteristics::SdrGamma22,
                primaries: ColorPrimaries::Bt709,
                tone_map_to_sdr: true,
                apply_dovi_rpu,
                hdr10_plus_dynamic,
                sdr_white_scale: 1.0,
                notes: "Linux SDR display; libplacebo tone-maps HDR/DV to BT.709",
            }
        }
    }
}

/// macOS `CAMetalLayer` EDR / ColorSync / `NSScreen` display color adapter descriptor.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct MacOsMetalEdrBackend {
    /// `NSScreen.maximumExtendedDynamicRangeColorComponentValue` (`1.0` = SDR only, `> 1.0` = EDR).
    pub max_edr_component_value: f32,
    pub wants_extended_dynamic_range_content: bool,
    pub bit_depth: u8,
    pub primaries: ColorPrimaries,
}

impl DisplayColorBackend for MacOsMetalEdrBackend {
    fn platform(&self) -> PlatformOs {
        PlatformOs::MacOs
    }

    fn protocol_name(&self) -> &'static str {
        "macOS CAMetalLayer EDR / ColorSync"
    }

    fn display_mode(&self) -> DisplayColorMode {
        if self.supports_hdr_passthrough() {
            DisplayColorMode::HdrExtendedDynamicRange {
                primaries: self.primaries,
                bit_depth: self.bit_depth.max(10),
                max_edr_headroom: self.max_edr_component_value,
            }
        } else {
            DisplayColorMode::Sdr {
                primaries: self.primaries,
                bit_depth: self.bit_depth.max(8),
                sdr_white: SdrWhiteLevel::default(),
            }
        }
    }

    fn supports_hdr_passthrough(&self) -> bool {
        self.wants_extended_dynamic_range_content
            && self.max_edr_component_value.is_finite()
            && self.max_edr_component_value > 1.05
    }

    fn supports_native_dolby_vision_signaling(&self) -> bool {
        false
    }

    fn plan_surface(&self, video_hdr: HdrFormat, video_active: bool) -> DisplaySurfacePlan {
        if !video_active || !video_hdr.is_hdr() {
            return DisplaySurfacePlan {
                format: SurfacePixelFormat::Bgra8Unorm,
                transfer: TransferCharacteristics::SdrGamma22,
                primaries: self.primaries,
                tone_map_to_sdr: false,
                apply_dovi_rpu: false,
                hdr10_plus_dynamic: false,
                sdr_white_scale: 1.0,
                notes: "macOS 8-bit SDR Metal layer",
            };
        }
        let apply_dovi_rpu = video_hdr.is_dolby_vision();
        let hdr10_plus_dynamic = matches!(
            video_hdr,
            HdrFormat::Hdr10Plus
                | HdrFormat::DolbyVision {
                    hdr10_plus_companion: true,
                    ..
                }
        );
        if self.supports_hdr_passthrough() {
            DisplaySurfacePlan {
                format: SurfacePixelFormat::Rgba16Float,
                transfer: TransferCharacteristics::ScRgbLinear,
                primaries: ColorPrimaries::DisplayP3,
                tone_map_to_sdr: false,
                apply_dovi_rpu,
                hdr10_plus_dynamic,
                sdr_white_scale: 1.0,
                notes: "macOS CAMetalLayer EDR linear extended-range surface via ColorSync",
            }
        } else {
            DisplaySurfacePlan {
                format: SurfacePixelFormat::Bgra8Unorm,
                transfer: TransferCharacteristics::SdrGamma22,
                primaries: ColorPrimaries::DisplayP3,
                tone_map_to_sdr: true,
                apply_dovi_rpu,
                hdr10_plus_dynamic,
                sdr_white_scale: 1.0,
                notes: "macOS SDR screen; tone-map HDR/DV into Display P3/BT.709",
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pq_st2084_eotf_oetf_roundtrip_is_accurate() {
        for nits in [0.0, 0.005, 1.0, 80.0, 100.0, 203.0, 1000.0, 4000.0, 10_000.0] {
            let code = pq_code_value_for_nits(nits);
            let recovered = pq_nits_for_code_value(code);
            let tolerance = (nits * 1e-5).max(1e-5);
            assert!(
                (recovered - nits).abs() <= tolerance,
                "nits={nits} code={code} recovered={recovered}"
            );
        }
        // Standard reference check: 100 nits ≈ 0.5081, 1000 nits ≈ 0.7518.
        assert!((pq_code_value_for_nits(100.0) - 0.5081).abs() < 0.001);
        assert!((pq_code_value_for_nits(1000.0) - 0.7518).abs() < 0.001);
    }

    #[test]
    fn hlg_oetf_matches_arib_std_b67_boundaries() {
        assert_eq!(hlg_oetf(0.0), 0.0);
        assert!((hlg_oetf(1.0 / 12.0) - 0.5).abs() < 1e-6);
        assert!((hlg_oetf(1.0) - 1.0).abs() < 1e-4);
    }

    #[test]
    fn windows_sdr_white_level_scales_against_80_nit_scrgb() {
        assert!((SdrWhiteLevel::from_windows_sdr_white_level(1000).nits - 80.0).abs() < 1e-4);
        assert!((SdrWhiteLevel::from_windows_sdr_white_level(2500).nits - 200.0).abs() < 1e-4);
        assert!((SdrWhiteLevel::from_windows_sdr_white_level(3000).scrgb_scale() - 3.0).abs() < 1e-4);
    }

    #[test]
    fn dolby_vision_profiles_5_7_8_1_8_2_8_4_parse_accurately() {
        assert_eq!(
            DolbyVisionProfile::parse("dvhe.05.06", DolbyVisionBaseLayer::NoneOrUnconfirmed),
            DolbyVisionProfile::Profile5
        );
        assert_eq!(
            DolbyVisionProfile::parse("dvhe.07.06", DolbyVisionBaseLayer::Hdr10),
            DolbyVisionProfile::Profile7Mel
        );
        assert_eq!(
            DolbyVisionProfile::parse("dvhe.07 FEL", DolbyVisionBaseLayer::Hdr10),
            DolbyVisionProfile::Profile7Fel
        );
        assert_eq!(
            DolbyVisionProfile::parse("dvhe.08", DolbyVisionBaseLayer::Hdr10),
            DolbyVisionProfile::Profile8_1
        );
        assert_eq!(
            DolbyVisionProfile::parse("dvhe.08", DolbyVisionBaseLayer::Sdr),
            DolbyVisionProfile::Profile8_2
        );
        assert_eq!(
            DolbyVisionProfile::parse("dvhe.08", DolbyVisionBaseLayer::Hlg),
            DolbyVisionProfile::Profile8_4
        );
    }

    #[test]
    fn cross_platform_display_backends_demote_idle_and_promote_hdr() {
        let win_hdr = WindowsDxgiDisplayBackend::from_windows_report(
            Some(WindowsDxgiDisplayBackend::DXGI_RGB_FULL_G2084_P2020),
            Some(10),
            Some(true),
            Some(true),
            SdrWhiteLevel::from_windows_sdr_white_level(2500),
        );
        // Idle / Home stays 8-bit BGRA8 (4 B/px).
        let idle = win_hdr.plan_surface(HdrFormat::Sdr, false);
        assert_eq!(idle.format, SurfacePixelFormat::Bgra8Unorm);
        assert_eq!(idle.format.bytes_per_pixel(), 4);

        // Active HDR10+ promotes to 10-bit PQ on Windows HDR desktop.
        let hdr_plan = win_hdr.plan_surface(HdrFormat::Hdr10Plus, true);
        assert_eq!(hdr_plan.format, SurfacePixelFormat::Rgb10A2Unorm);
        assert!(hdr_plan.hdr10_plus_dynamic);
        assert!(!hdr_plan.tone_map_to_sdr);
        assert!((hdr_plan.sdr_white_scale - 2.5).abs() < 1e-4);

        // Linux Wayland wp_color_management_v1 vs X11 fallback.
        let wayland = LinuxColorDisplayBackend {
            protocol: LinuxDisplayProtocol::WaylandColorManagementV1,
            hdr_output_active: true,
            bit_depth: 10,
            max_luminance_nits: 1000.0,
            sdr_white: SdrWhiteLevel::from_nits(200.0),
        };
        assert!(wayland.supports_hdr_passthrough());
        assert_eq!(
            wayland.plan_surface(HdrFormat::Hdr10, true).format,
            SurfacePixelFormat::Rgb10A2Unorm
        );

        let x11 = LinuxColorDisplayBackend {
            protocol: LinuxDisplayProtocol::X11SdrFallback,
            ..wayland
        };
        assert!(!x11.supports_hdr_passthrough());
        assert!(x11.plan_surface(HdrFormat::Hdr10, true).tone_map_to_sdr);

        // macOS CAMetalLayer EDR.
        let mac_edr = MacOsMetalEdrBackend {
            max_edr_component_value: 2.0,
            wants_extended_dynamic_range_content: true,
            bit_depth: 10,
            primaries: ColorPrimaries::DisplayP3,
        };
        assert!(mac_edr.supports_hdr_passthrough());
        assert_eq!(
            mac_edr.plan_surface(HdrFormat::Hlg, true).format,
            SurfacePixelFormat::Rgba16Float
        );
    }

    #[test]
    fn mastering_volume_and_cll_validation() {
        assert!(MasteringDisplayVolume::P3_D65_1000_NITS.is_valid());
        assert_eq!(ChromaticityPoint::D65_WHITE.to_st2086_u16(), (15635, 16450));
        assert!(ContentLightLevel { max_cll_nits: 1000, max_fall_nits: 400 }.is_declared());
        assert!(!ContentLightLevel { max_cll_nits: 400, max_fall_nits: 500 }.is_declared());
    }
}

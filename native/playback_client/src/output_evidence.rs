#![forbid(unsafe_code)]

use crate::{
    Engine,
    source_evidence::{CompatibleBase, ProbeStatus, SourceEvidence, VideoSignal},
};
use axle_core::{
    DisplayColorBackend, DisplayColorMode, SdrWhiteLevel, WindowsDxgiDisplayBackend,
};

// DXGI_COLOR_SPACE_TYPE values from dxgicommon.h. Only explicitly matched
// combinations drive a display-specific policy. A capability bit alone cannot.
const RGB_FULL_G22_P709: i32 = 0;
const RGB_STUDIO_G22_P709: i32 = 2;
const RGB_FULL_PQ_P2020: i32 = 12;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct OutputEvidence {
    space: Option<i32>,
    bits: Option<i32>,
    hdr_supported: Option<bool>,
    hdr_active: Option<bool>,
}

impl OutputEvidence {
    /// Cached Windows report: DXGI color space, bits per color, HDR supported,
    /// HDR active. Each -1 denotes an unreported field.
    pub fn from_windows(report: Option<(i32, i32, i32, i32)>) -> Self {
        let Some((space, bits, supported, active)) = report else {
            return Self::default();
        };
        fn flag(value: i32) -> Option<bool> {
            match value {
                0 => Some(false),
                1 => Some(true),
                _ => None,
            }
        }
        Self {
            space: (space >= 0).then_some(space),
            bits: (1..=16).contains(&bits).then_some(bits),
            hdr_supported: flag(supported),
            hdr_active: flag(active),
        }
    }

    pub(crate) fn sdr_709(self) -> bool {
        self.hdr_active == Some(false)
            && matches!(self.space, Some(RGB_FULL_G22_P709 | RGB_STUDIO_G22_P709))
    }

    fn pq_10(self) -> bool {
        self.hdr_active == Some(true)
            && self.hdr_supported != Some(false)
            && self.space == Some(RGB_FULL_PQ_P2020)
            && matches!(self.bits, Some(10 | 12 | 16))
    }

    /// Convert Windows DXGI observations into the cross-platform `axle_core::DisplayColorMode`.
    pub fn to_display_color_mode(self) -> DisplayColorMode {
        let backend = WindowsDxgiDisplayBackend::from_windows_report(
            self.space,
            self.bits.and_then(|b| u8::try_from(b).ok()),
            self.hdr_supported,
            self.hdr_active,
            SdrWhiteLevel::default(),
        );
        backend.display_mode()
    }

    pub fn trace(self) -> String {
        let flag = |v: Option<bool>| v.map_or(-1, i32::from);
        format!(
            "display_dxgi={} display_bits={} windows_hdr_supported={} windows_hdr_active={} display_class={}",
            self.space.unwrap_or(-1),
            self.bits.unwrap_or(-1),
            flag(self.hdr_supported),
            flag(self.hdr_active),
            if self.pq_10() {
                "hdr-pq10"
            } else if self.sdr_709() {
                "sdr-709"
            } else {
                "unconfirmed"
            }
        )
    }

    pub fn description(self) -> String {
        if self == Self::default() {
            return "Windows display mode unavailable".into();
        }
        let active = match self.hdr_active {
            Some(true) => "on",
            Some(false) => "off",
            None => "unknown",
        };
        let space = match self.space {
            Some(RGB_FULL_PQ_P2020) => "BT.2020 PQ".into(),
            Some(RGB_FULL_G22_P709 | RGB_STUDIO_G22_P709) => "BT.709 gamma 2.2".into(),
            Some(n) => format!("DXGI colour space {n}"),
            None => "unknown colour space".into(),
        };
        let depth = self
            .bits
            .map_or_else(|| "unreported bit depth".into(), |n| format!("{n} bits per colour"));
        format!("Windows HDR {active}, {space}, {depth}")
    }
}

impl SourceEvidence {
    /// Only confirmed encryption of the container or relevant stream blocks
    /// automatic dispatch. Bare URLs and missing fields have no such meaning.
    pub fn automatic_block_reason(&self) -> Option<&'static str> {
        (self.encrypted && self.has_header())
            .then_some("Encryption is signalled. This package has no authorized protected-media provider.")
    }

    pub fn presentation(&self, engine: Engine, output: OutputEvidence) -> String {
        if let Some(note) = self.automatic_block_reason() {
            return note.into();
        }
        let mut notes = Vec::new();
        let signal = self.video_signal();
        if self.qualified_video() || matches!(signal, Some(VideoSignal::DolbyVision(_))) {
            if self.status == ProbeStatus::Limited {
                notes.push("Stream inspection was limited.");
            }
            let base = self.compatible_base();
            if self.hdr10_plus_signalled() {
                notes.push(if engine == Engine::Mpv {
                    "HDR10+ is signalled. libmpv gpu-next applies dynamic tone-mapping via libplacebo; end-to-end dynamic metadata delivery is unverified."
                } else {
                    "HDR10+ is signalled. End-to-end dynamic metadata delivery is unverified."
                });
            }
            if self.dolby_vision {
                notes.push(match base {
                    CompatibleBase::Hdr10 => "An HDR10-compatible base is signalled.",
                    CompatibleBase::Hlg => "An HLG base is signalled.",
                    CompatibleBase::Sdr => "An SDR-compatible base is signalled.",
                    CompatibleBase::Unconfirmed => "No compatible HDR10, HLG or SDR base was identified.",
                });
                notes.push(if engine == Engine::Mpc {
                    "Native Dolby Vision output is unverified for the compatibility player."
                } else if engine == Engine::Mpv {
                    "libmpv gpu-next reshapes Dolby Vision RPU via libplacebo; the packaged composition presenter has no native Dolby Vision signalling path."
                } else {
                    "The packaged composition presenter has no native Dolby Vision signalling path."
                });
            }
            let hdr_input = !matches!(
                signal,
                None | Some(VideoSignal::DolbyVision(CompatibleBase::Unconfirmed | CompatibleBase::Sdr))
            );
            if hdr_input {
                notes.push(if engine == Engine::Mpc {
                    "The compatibility player's active renderer format is unverified."
                } else if output.sdr_709() {
                    "HDR-to-SDR conversion is available for the reported SDR output."
                } else if output.pq_10() && (base == CompatibleBase::Hlg || self.hlg) {
                    if engine == Engine::Mpv {
                        "The desktop uses PQ. libmpv gpu-next maps HLG via target-colorspace-hint; HLG-to-PQ conversion is unverified."
                    } else {
                        "The desktop uses PQ. HLG-to-PQ conversion is unverified."
                    }
                } else if output.pq_10()
                    && matches!(engine, Engine::MpcNative | Engine::Mpv)
                    && base == CompatibleBase::Hdr10
                {
                    "The native presenter supports a 10-bit PQ swap chain and HDR10 metadata."
                } else if output.pq_10() {
                    "The reported output accepts a 10-bit PQ desktop. Video presentation is unverified."
                } else {
                    "A matching active HDR output has not been confirmed."
                });
            }
            if engine != Engine::Mpc && self.depth == 8 && output.pq_10() {
                notes.push("The source is 8-bit even though the desktop reports higher precision.");
            }
            if engine != Engine::Mpc && output.bits == Some(8) && matches!(self.depth, 10 | 12) {
                notes.push(if self.depth == 10 {
                    "Windows reports 8 bits per colour for a 10-bit source."
                } else {
                    "Windows reports 8 bits per colour for a 12-bit source."
                });
            }
            if self.depth > 10 {
                notes.push("The package has no verified video path preserving more than 10 bits per colour.");
            }
        }
        let audio_note;
        if let Some(dolby) = self.first_dolby_audio() {
            audio_note = format!(
                "The first audio stream signals {}. Active track, bitstream and Atmos output are unverified.",
                dolby.label()
            );
            notes.push(&audio_note);
        }
        notes.push("Physical output is unverified.");
        notes.join(" ")
    }
}

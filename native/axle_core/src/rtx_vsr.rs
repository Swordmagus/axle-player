//! Unified NVIDIA RTX Video Super Resolution (VSR) toggle-only policy.
//!
//! Policy invariants:
//! 1. Toggle-only: the player enables or disables VSR; quality (1–4 / Auto)
//!    belongs exclusively to NVIDIA App / NVIDIA Control Panel.
//! 2. Read-only hardware/driver probing: the player NEVER mutates NVIDIA
//!    driver settings or registry values.
//! 3. Strictly hidden whenever the active engine does not support VSR,
//!    NVIDIA VSR is disabled in the driver, the GPU is not an eligible RTX
//!    model, or the source dimensions are outside the supported range.
#![forbid(unsafe_code)]

use crate::routing::EngineKind;

/// Bitmask matching `media::rtx` in `native/src/rtx_adapter.h`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct RtxStatusFlags(pub u32);

impl RtxStatusFlags {
    pub const AVAILABLE: u32 = 1;
    pub const REQUESTED: u32 = 2;
    pub const RENDERER_ENABLED: u32 = 4;

    pub const fn available(self) -> bool {
        (self.0 & Self::AVAILABLE) != 0
    }

    pub const fn requested(self) -> bool {
        (self.0 & Self::REQUESTED) != 0
    }

    pub const fn renderer_enabled(self) -> bool {
        (self.0 & Self::RENDERER_ENABLED) != 0
    }
}

/// UI presentation & toggle state for NVIDIA RTX VSR.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RtxToggleState {
    /// Control MUST be hidden from transport bar and Video menu.
    Hidden,
    /// Control visible and toggle is OFF.
    Off,
    /// Control visible; user toggled ON and renderer is configuring/reopening.
    PendingOn,
    /// Control visible and renderer confirmed RTX VSR active.
    Active,
}

impl RtxToggleState {
    pub const fn visible(self) -> bool {
        !matches!(self, Self::Hidden)
    }

    pub const fn is_on(self) -> bool {
        matches!(self, Self::PendingOn | Self::Active)
    }

    pub const fn next_toggle_target(self) -> Option<bool> {
        match self {
            Self::Hidden => None,
            Self::Off => Some(true),
            Self::PendingOn | Self::Active => Some(false),
        }
    }
}

/// Unified RTX VSR eligibility and toggle policy shared across Mpv, MpcNative, and Vlc.
pub struct RtxPolicy;

impl RtxPolicy {
    /// Quality levels are controlled exclusively by NVIDIA App (like YouTube).
    pub const fn allows_quality_override() -> bool {
        false
    }

    /// Engines that implement native RTX VSR integration.
    pub const fn engine_supported(engine: EngineKind) -> bool {
        matches!(engine, EngineKind::Mpv | EngineKind::MpcNative | EngineKind::Vlc)
    }

    /// Parity with C++ `media::rtx::supportsSize` (`<= 2560x1440` or portrait `<= 1440x2560`).
    pub const fn supports_dimensions(width: u32, height: u32) -> bool {
        width > 0
            && height > 0
            && ((width <= 2560 && height <= 1440) || (width <= 1440 && height <= 2560))
    }

    /// Parity with C++ `media::rtx::enabled` (NVIDIA driver registry consent 1..=5).
    pub const fn driver_consent_value_enabled(value: u32) -> bool {
        value >= 1 && value <= 5
    }

    /// Parity with C++ `media::rtx::supportedModel` (NVIDIA GeForce RTX 20xx–50xx).
    pub fn supported_gpu_model(name: &str) -> bool {
        const PREFIX: &str = "NVIDIA GeForce RTX ";
        let Some(rest) = name.strip_prefix(PREFIX) else {
            return false;
        };
        let bytes = rest.as_bytes();
        bytes.len() >= 4
            && matches!(bytes[0], b'2'..=b'5')
            && bytes[1] == b'0'
            && bytes[2].is_ascii_digit()
            && bytes[3].is_ascii_digit()
            && (bytes.len() == 4 || bytes[4] == b' ')
    }

    /// Compute the truthful toggle state from the active engine and backend status flags.
    pub const fn evaluate(
        engine: EngineKind,
        flags: RtxStatusFlags,
        has_active_video: bool,
    ) -> RtxToggleState {
        if !has_active_video || !Self::engine_supported(engine) || !flags.available() {
            return RtxToggleState::Hidden;
        }
        if flags.renderer_enabled() {
            RtxToggleState::Active
        } else if flags.requested() {
            RtxToggleState::PendingOn
        } else {
            RtxToggleState::Off
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn toggle_only_invariant_never_allows_quality_override() {
        assert!(!RtxPolicy::allows_quality_override());
    }

    #[test]
    fn gpu_model_dimensions_and_driver_consent_match_cpp_adapter() {
        assert!(RtxPolicy::supported_gpu_model("NVIDIA GeForce RTX 2060"));
        assert!(RtxPolicy::supported_gpu_model("NVIDIA GeForce RTX 3080 Ti"));
        assert!(RtxPolicy::supported_gpu_model("NVIDIA GeForce RTX 4090"));
        assert!(RtxPolicy::supported_gpu_model("NVIDIA GeForce RTX 5090"));
        assert!(!RtxPolicy::supported_gpu_model("NVIDIA GeForce GTX 1080"));
        assert!(!RtxPolicy::supported_gpu_model("AMD Radeon RX 7900 XTX"));
        assert!(!RtxPolicy::supported_gpu_model("Intel Arc A770"));

        assert!(RtxPolicy::supports_dimensions(1920, 1080));
        assert!(RtxPolicy::supports_dimensions(2560, 1440));
        assert!(RtxPolicy::supports_dimensions(1440, 2560));
        assert!(!RtxPolicy::supports_dimensions(3840, 2160));
        assert!(!RtxPolicy::supports_dimensions(0, 1080));

        assert!(!RtxPolicy::driver_consent_value_enabled(0));
        for v in 1..=5 {
            assert!(RtxPolicy::driver_consent_value_enabled(v));
        }
        assert!(!RtxPolicy::driver_consent_value_enabled(6));
    }

    #[test]
    fn hides_button_when_unsupported_or_unavailable_and_supports_all_core_engines() {
        let avail = RtxStatusFlags(RtxStatusFlags::AVAILABLE);
        let active = RtxStatusFlags(
            RtxStatusFlags::AVAILABLE | RtxStatusFlags::REQUESTED | RtxStatusFlags::RENDERER_ENABLED,
        );
        for engine in [EngineKind::Mpv, EngineKind::MpcNative, EngineKind::Vlc] {
            assert_eq!(RtxPolicy::evaluate(engine, RtxStatusFlags(0), true), RtxToggleState::Hidden);
            assert_eq!(RtxPolicy::evaluate(engine, avail, false), RtxToggleState::Hidden);
            assert_eq!(RtxPolicy::evaluate(engine, avail, true), RtxToggleState::Off);
            assert_eq!(RtxPolicy::evaluate(engine, active, true), RtxToggleState::Active);
            assert_eq!(RtxPolicy::evaluate(engine, active, true).next_toggle_target(), Some(false));
        }
        assert_eq!(
            RtxPolicy::evaluate(EngineKind::MpcCompat, active, true),
            RtxToggleState::Hidden
        );
    }
}

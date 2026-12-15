//! Dolby Digital, Dolby Digital Plus / Atmos JOC, Dolby TrueHD / Atmos,
//! DTS / DTS-HD MA / DTS:X, PCM / FLAC standards, ITU-R BS.1770-4 / EBU R128
//! loudness, and cross-platform audio output negotiation (WASAPI, PipeWire/ALSA, CoreAudio).
#![forbid(unsafe_code)]

use crate::color_hdr::PlatformOs;

/// Standardized audio codec classification.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum AudioCodec {
    #[default]
    Unknown,
    Pcm,
    Flac,
    Alac,
    Aac,
    Opus,
    Vorbis,
    Mp3,
    /// Dolby Digital (AC-3).
    DolbyDigital,
    /// Dolby Digital Plus (E-AC-3).
    DolbyDigitalPlus,
    /// Dolby Digital Plus with Dolby Atmos Joint Object Coding (E-AC-3 JOC).
    DolbyDigitalPlusAtmos,
    /// Dolby TrueHD (MLP FBA lossless).
    DolbyTrueHd,
    /// Dolby TrueHD with Dolby Atmos spatial object metadata (MLP FBA 16-ch).
    DolbyTrueHdAtmos,
    /// DTS Digital Surround (Core).
    Dts,
    /// DTS-HD High Resolution Audio.
    DtsHdHighRes,
    /// DTS-HD Master Audio (lossless).
    DtsHdMasterAudio,
    /// DTS:X object-based surround.
    DtsX,
}

impl AudioCodec {
    /// Parse MediaInfo / FFmpeg audio format and commercial/profile tags.
    ///
    /// Never invents Atmos or DTS:X when only a base stream codec is reported.
    pub fn parse_label(codec: &str, profile: &str) -> Self {
        let c = codec.trim();
        let p = profile.trim();
        let has = |haystack: &str, needle: &str| {
            haystack.to_ascii_lowercase().contains(&needle.to_ascii_lowercase())
        };

        if c.eq_ignore_ascii_case("MLP FBA 16-ch")
            || ((c.eq_ignore_ascii_case("MLP FBA")
                || c.eq_ignore_ascii_case("TrueHD")
                || c.eq_ignore_ascii_case("Dolby TrueHD"))
                && has(p, "Atmos"))
        {
            Self::DolbyTrueHdAtmos
        } else if c.eq_ignore_ascii_case("MLP FBA")
            || c.eq_ignore_ascii_case("TrueHD")
            || c.eq_ignore_ascii_case("Dolby TrueHD")
        {
            Self::DolbyTrueHd
        } else if (c.eq_ignore_ascii_case("E-AC-3")
            || c.eq_ignore_ascii_case("EAC3")
            || c.eq_ignore_ascii_case("E-AC-3 JOC"))
            && (has(c, "JOC") || has(p, "JOC") || has(p, "Atmos"))
        {
            Self::DolbyDigitalPlusAtmos
        } else if c.eq_ignore_ascii_case("E-AC-3")
            || c.eq_ignore_ascii_case("EAC3")
            || c.eq_ignore_ascii_case("Dolby Digital Plus")
        {
            Self::DolbyDigitalPlus
        } else if c.eq_ignore_ascii_case("AC-3")
            || c.eq_ignore_ascii_case("AC3")
            || c.eq_ignore_ascii_case("Dolby Digital")
        {
            Self::DolbyDigital
        } else if c.eq_ignore_ascii_case("DTS:X")
            || c.eq_ignore_ascii_case("DTS XLL X")
            || (has(c, "DTS") && (has(p, "DTS:X") || has(p, "XLL X")))
        {
            Self::DtsX
        } else if c.eq_ignore_ascii_case("DTS-HD MA")
            || c.eq_ignore_ascii_case("DTS XLL")
            || (has(c, "DTS") && (has(p, "MA") || has(p, "XLL")))
        {
            Self::DtsHdMasterAudio
        } else if c.eq_ignore_ascii_case("DTS-HD HRA")
            || (has(c, "DTS") && (has(p, "HRA") || has(p, "XBR")))
        {
            Self::DtsHdHighRes
        } else if c.eq_ignore_ascii_case("DTS") || c.eq_ignore_ascii_case("DCA") {
            Self::Dts
        } else if c.eq_ignore_ascii_case("PCM") || has(c, "pcm_") {
            Self::Pcm
        } else if c.eq_ignore_ascii_case("FLAC") {
            Self::Flac
        } else if c.eq_ignore_ascii_case("ALAC") {
            Self::Alac
        } else if c.eq_ignore_ascii_case("AAC") {
            Self::Aac
        } else if c.eq_ignore_ascii_case("Opus") {
            Self::Opus
        } else if c.eq_ignore_ascii_case("Vorbis") {
            Self::Vorbis
        } else if c.eq_ignore_ascii_case("MPEG Audio") || c.eq_ignore_ascii_case("MP3") {
            Self::Mp3
        } else {
            Self::Unknown
        }
    }

    pub const fn is_dolby(self) -> bool {
        matches!(
            self,
            Self::DolbyDigital
                | Self::DolbyDigitalPlus
                | Self::DolbyDigitalPlusAtmos
                | Self::DolbyTrueHd
                | Self::DolbyTrueHdAtmos
        )
    }

    pub const fn is_dts(self) -> bool {
        matches!(
            self,
            Self::Dts | Self::DtsHdHighRes | Self::DtsHdMasterAudio | Self::DtsX
        )
    }

    pub const fn is_object_audio(self) -> bool {
        matches!(
            self,
            Self::DolbyDigitalPlusAtmos | Self::DolbyTrueHdAtmos | Self::DtsX
        )
    }

    pub const fn is_lossless(self) -> bool {
        matches!(
            self,
            Self::Pcm
                | Self::Flac
                | Self::Alac
                | Self::DolbyTrueHd
                | Self::DolbyTrueHdAtmos
                | Self::DtsHdMasterAudio
                | Self::DtsX
        )
    }

    pub const fn label(self) -> &'static str {
        match self {
            Self::Unknown => "Unknown",
            Self::Pcm => "PCM",
            Self::Flac => "FLAC",
            Self::Alac => "ALAC",
            Self::Aac => "AAC",
            Self::Opus => "Opus",
            Self::Vorbis => "Vorbis",
            Self::Mp3 => "MP3",
            Self::DolbyDigital => "Dolby Digital (AC-3)",
            Self::DolbyDigitalPlus => "Dolby Digital Plus (E-AC-3)",
            Self::DolbyDigitalPlusAtmos => "Dolby Digital Plus + Atmos (E-AC-3 JOC)",
            Self::DolbyTrueHd => "Dolby TrueHD",
            Self::DolbyTrueHdAtmos => "Dolby TrueHD + Atmos",
            Self::Dts => "DTS",
            Self::DtsHdHighRes => "DTS-HD High Resolution",
            Self::DtsHdMasterAudio => "DTS-HD Master Audio",
            Self::DtsX => "DTS:X",
        }
    }
}

/// Physical or logical speaker channel layout.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum ChannelLayout {
    #[default]
    Unknown,
    Mono,
    Stereo,
    Surround51,
    Surround71,
    Atmos512,
    Atmos714,
}

impl ChannelLayout {
    pub const fn channel_count(self) -> u8 {
        match self {
            Self::Unknown => 0,
            Self::Mono => 1,
            Self::Stereo => 2,
            Self::Surround51 => 6,
            Self::Surround71 => 8,
            Self::Atmos512 => 8,
            Self::Atmos714 => 12,
        }
    }

    pub const fn from_count(channels: u8) -> Self {
        match channels {
            1 => Self::Mono,
            2 => Self::Stereo,
            6 => Self::Surround51,
            8 => Self::Surround71,
            12 => Self::Atmos714,
            _ => Self::Unknown,
        }
    }
}

/// Broadcast / cinema / consumer loudness normalization targets.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum LoudnessStandard {
    /// ITU-R BS.1770-4 / ATSC A/85 (-24.0 LKFS, -2.0 dBTP true-peak ceiling).
    ItuBs1770_4,
    /// EBU R128 (-23.0 LUFS, -1.0 dBTP true-peak ceiling).
    #[default]
    EbuR128,
    /// ReplayGain 2.0 (-18.0 LUFS, -1.0 dBTP true-peak ceiling).
    ReplayGain,
}

impl LoudnessStandard {
    pub const fn target_lufs(self) -> f32 {
        match self {
            Self::ItuBs1770_4 => -24.0,
            Self::EbuR128 => -23.0,
            Self::ReplayGain => -18.0,
        }
    }

    pub const fn max_true_peak_dbtp(self) -> f32 {
        match self {
            Self::ItuBs1770_4 => -2.0,
            Self::EbuR128 | Self::ReplayGain => -1.0,
        }
    }
}

/// Measured ITU-R BS.1770-4 / EBU R128 loudness statistics.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct LoudnessMetrics {
    pub integrated_lufs: f32,
    pub true_peak_dbtp: f32,
    pub loudness_range_lu: f32,
}

impl LoudnessMetrics {
    /// Compute safe gain adjustment in dB clamped so the true peak never exceeds
    /// the standard's ceiling.
    pub fn recommended_gain_db(&self, standard: LoudnessStandard) -> f32 {
        if !self.integrated_lufs.is_finite() || !self.true_peak_dbtp.is_finite() {
            return 0.0;
        }
        let raw_gain = standard.target_lufs() - self.integrated_lufs;
        let max_safe_gain = standard.max_true_peak_dbtp() - self.true_peak_dbtp;
        raw_gain.min(max_safe_gain).clamp(-24.0, 18.0)
    }
}

/// Active endpoint audio capabilities.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct AudioEndpointCapabilities {
    pub channels: ChannelLayout,
    pub max_sample_rate_hz: u32,
    pub exclusive_bitstream: bool,
    pub supports_ac3: bool,
    pub supports_eac3_joc: bool,
    pub supports_truehd_atmos: bool,
    pub supports_dts_hd: bool,
    pub supports_dtsx: bool,
    pub headphones: bool,
    pub spatial_virtualizer_active: bool,
}

impl Default for AudioEndpointCapabilities {
    fn default() -> Self {
        Self::stereo_speakers()
    }
}

impl AudioEndpointCapabilities {
    pub const fn stereo_speakers() -> Self {
        Self {
            channels: ChannelLayout::Stereo,
            max_sample_rate_hz: 48_000,
            exclusive_bitstream: false,
            supports_ac3: false,
            supports_eac3_joc: false,
            supports_truehd_atmos: false,
            supports_dts_hd: false,
            supports_dtsx: false,
            headphones: false,
            spatial_virtualizer_active: false,
        }
    }

    pub const fn stereo_headphones(spatial_virtualizer_active: bool) -> Self {
        Self {
            headphones: true,
            spatial_virtualizer_active,
            ..Self::stereo_speakers()
        }
    }

    pub const fn hdmi_earc_avr() -> Self {
        Self {
            channels: ChannelLayout::Atmos714,
            max_sample_rate_hz: 192_000,
            exclusive_bitstream: true,
            supports_ac3: true,
            supports_eac3_joc: true,
            supports_truehd_atmos: true,
            supports_dts_hd: true,
            supports_dtsx: true,
            headphones: false,
            spatial_virtualizer_active: false,
        }
    }
}

/// Negotiated audio delivery strategy.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AudioDeliveryMode {
    BitstreamPassthrough,
    MultichannelPcm,
    StereoDownmix,
    SpatialHeadphoneVirtualization,
}

/// Truthful result of audio format negotiation.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct AudioDeliveryPlan {
    pub mode: AudioDeliveryMode,
    pub output_channels: ChannelLayout,
    pub stereo_fold_applied: bool,
    pub object_metadata_preserved: bool,
    pub reason: &'static str,
}

/// Negotiate audio delivery truthfully for the source codec and endpoint.
pub fn negotiate_audio_delivery(
    codec: AudioCodec,
    source_channels: ChannelLayout,
    endpoint: &AudioEndpointCapabilities,
) -> AudioDeliveryPlan {
    let can_bitstream = endpoint.exclusive_bitstream
        && match codec {
            AudioCodec::DolbyTrueHd | AudioCodec::DolbyTrueHdAtmos => endpoint.supports_truehd_atmos,
            AudioCodec::DolbyDigitalPlus | AudioCodec::DolbyDigitalPlusAtmos => {
                endpoint.supports_eac3_joc
            }
            AudioCodec::DolbyDigital => endpoint.supports_ac3,
            AudioCodec::DtsX => endpoint.supports_dtsx,
            AudioCodec::Dts | AudioCodec::DtsHdHighRes | AudioCodec::DtsHdMasterAudio => {
                endpoint.supports_dts_hd
            }
            _ => false,
        };

    if can_bitstream {
        return AudioDeliveryPlan {
            mode: AudioDeliveryMode::BitstreamPassthrough,
            output_channels: endpoint.channels,
            stereo_fold_applied: false,
            object_metadata_preserved: codec.is_object_audio(),
            reason: "exclusive-hdmi-bitstream-passthrough",
        };
    }

    let source_count = source_channels.channel_count();
    let endpoint_count = endpoint.channels.channel_count();

    if endpoint.headphones && endpoint.spatial_virtualizer_active && source_count > 2 {
        return AudioDeliveryPlan {
            mode: AudioDeliveryMode::SpatialHeadphoneVirtualization,
            output_channels: ChannelLayout::Stereo,
            stereo_fold_applied: false,
            object_metadata_preserved: false,
            reason: "spatial-headphone-virtualizer",
        };
    }

    if source_count > 2 && endpoint_count >= 6 {
        let out = if source_count >= 8 && endpoint_count >= 8 {
            ChannelLayout::Surround71
        } else {
            ChannelLayout::Surround51
        };
        return AudioDeliveryPlan {
            mode: AudioDeliveryMode::MultichannelPcm,
            output_channels: out,
            stereo_fold_applied: false,
            object_metadata_preserved: false,
            reason: "decoded-multichannel-pcm",
        };
    }

    let stereo_fold_applied = source_count > 2 && endpoint_count <= 2;
    AudioDeliveryPlan {
        mode: AudioDeliveryMode::StereoDownmix,
        output_channels: if endpoint.channels == ChannelLayout::Mono {
            ChannelLayout::Mono
        } else {
            ChannelLayout::Stereo
        },
        stereo_fold_applied,
        object_metadata_preserved: false,
        reason: if stereo_fold_applied {
            "itu-bs775-stereo-downmix"
        } else {
            "native-stereo-pcm"
        },
    }
}

/// Cross-platform audio output backend trait (`BUG-055`).
pub trait AudioOutputBackend {
    fn platform(&self) -> PlatformOs;
    fn api_name(&self) -> &'static str;
    fn capabilities(&self) -> AudioEndpointCapabilities;
    fn negotiate(&self, codec: AudioCodec, source_channels: ChannelLayout) -> AudioDeliveryPlan {
        negotiate_audio_delivery(codec, source_channels, &self.capabilities())
    }
}

#[derive(Clone, Copy, Debug)]
pub struct WindowsWasapiBackend {
    pub exclusive_mode: bool,
    pub endpoints: AudioEndpointCapabilities,
}

impl AudioOutputBackend for WindowsWasapiBackend {
    fn platform(&self) -> PlatformOs {
        PlatformOs::Windows
    }

    fn api_name(&self) -> &'static str {
        if self.exclusive_mode {
            "Windows WASAPI Exclusive"
        } else {
            "Windows WASAPI Shared"
        }
    }

    fn capabilities(&self) -> AudioEndpointCapabilities {
        AudioEndpointCapabilities {
            exclusive_bitstream: self.exclusive_mode && self.endpoints.exclusive_bitstream,
            ..self.endpoints
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct LinuxPipeWireAlsaBackend {
    pub use_alsa_exclusive: bool,
    pub endpoints: AudioEndpointCapabilities,
}

impl AudioOutputBackend for LinuxPipeWireAlsaBackend {
    fn platform(&self) -> PlatformOs {
        PlatformOs::Linux
    }

    fn api_name(&self) -> &'static str {
        if self.use_alsa_exclusive {
            "Linux ALSA Exclusive"
        } else {
            "Linux PipeWire"
        }
    }

    fn capabilities(&self) -> AudioEndpointCapabilities {
        self.endpoints
    }
}

#[derive(Clone, Copy, Debug)]
pub struct MacOsCoreAudioBackend {
    pub hog_mode: bool,
    pub endpoints: AudioEndpointCapabilities,
}

impl AudioOutputBackend for MacOsCoreAudioBackend {
    fn platform(&self) -> PlatformOs {
        PlatformOs::MacOs
    }

    fn api_name(&self) -> &'static str {
        if self.hog_mode {
            "macOS CoreAudio Hog Mode"
        } else {
            "macOS CoreAudio HAL"
        }
    }

    fn capabilities(&self) -> AudioEndpointCapabilities {
        self.endpoints
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_dolby_and_dts_codecs_without_inventing_atmos() {
        assert_eq!(AudioCodec::parse_label("AC-3", ""), AudioCodec::DolbyDigital);
        assert_eq!(AudioCodec::parse_label("E-AC-3", ""), AudioCodec::DolbyDigitalPlus);
        assert_eq!(
            AudioCodec::parse_label("E-AC-3", "Dolby Digital Plus with Dolby Atmos / JOC"),
            AudioCodec::DolbyDigitalPlusAtmos
        );
        assert_eq!(AudioCodec::parse_label("MLP FBA", ""), AudioCodec::DolbyTrueHd);
        assert_eq!(
            AudioCodec::parse_label("MLP FBA 16-ch", ""),
            AudioCodec::DolbyTrueHdAtmos
        );
        assert_eq!(AudioCodec::parse_label("DTS", "XLL"), AudioCodec::DtsHdMasterAudio);
        assert_eq!(AudioCodec::parse_label("DTS", "XLL X"), AudioCodec::DtsX);
        assert_eq!(AudioCodec::parse_label("FLAC", ""), AudioCodec::Flac);
    }

    #[test]
    fn negotiates_bitstream_vs_stereo_fold_truthfully() {
        let avr = WindowsWasapiBackend {
            exclusive_mode: true,
            endpoints: AudioEndpointCapabilities::hdmi_earc_avr(),
        };
        let atmos_plan = avr.negotiate(AudioCodec::DolbyTrueHdAtmos, ChannelLayout::Surround71);
        assert_eq!(atmos_plan.mode, AudioDeliveryMode::BitstreamPassthrough);
        assert!(atmos_plan.object_metadata_preserved);
        assert!(!atmos_plan.stereo_fold_applied);

        let phones = MacOsCoreAudioBackend {
            hog_mode: false,
            endpoints: AudioEndpointCapabilities::stereo_headphones(false),
        };
        let fold = phones.negotiate(AudioCodec::DolbyTrueHdAtmos, ChannelLayout::Surround71);
        assert_eq!(fold.mode, AudioDeliveryMode::StereoDownmix);
        assert!(fold.stereo_fold_applied);
        assert!(!fold.object_metadata_preserved);

        let pipewire = LinuxPipeWireAlsaBackend {
            use_alsa_exclusive: false,
            endpoints: AudioEndpointCapabilities {
                channels: ChannelLayout::Surround51,
                ..AudioEndpointCapabilities::stereo_speakers()
            },
        };
        let pcm = pipewire.negotiate(AudioCodec::DtsHdMasterAudio, ChannelLayout::Surround71);
        assert_eq!(pcm.mode, AudioDeliveryMode::MultichannelPcm);
        assert_eq!(pcm.output_channels, ChannelLayout::Surround51);
    }

    #[test]
    fn loudness_gain_clamps_to_prevent_true_peak_clipping() {
        let quiet = LoudnessMetrics {
            integrated_lufs: -28.0,
            true_peak_dbtp: -8.0,
            loudness_range_lu: 7.0,
        };
        // EBU R128 target -23 -> +5 dB, peak becomes -3 dBTP (<= -1 dBTP).
        assert!((quiet.recommended_gain_db(LoudnessStandard::EbuR128) - 5.0).abs() < 1e-4);

        let dynamic = LoudnessMetrics {
            integrated_lufs: -30.0,
            true_peak_dbtp: -2.5,
            loudness_range_lu: 18.0,
        };
        // Raw gain +7 dB would clip above -1 dBTP; clamped to +1.5 dB.
        assert!((dynamic.recommended_gain_db(LoudnessStandard::EbuR128) - 1.5).abs() < 1e-4);
    }
}

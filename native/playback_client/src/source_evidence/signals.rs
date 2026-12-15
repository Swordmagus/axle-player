//! Routing consumes the header fields collected by the bounded bridge reader.
#![forbid(unsafe_code)]

use axle_core::{
    AudioCodec, DolbyVisionBaseLayer, DolbyVisionProfile, HdrFormat,
};

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub enum ProbeStatus {
    #[default]
    NotProbed,
    Observed,
    Unavailable,
    Limited,
    TimedOut,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(crate) enum CompatibleBase {
    Hdr10,
    Hlg,
    Sdr,
    Unconfirmed,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(crate) enum VideoSignal {
    DolbyVision(CompatibleBase),
    Hdr10Plus,
    Hdr10,
    Pq,
    Hlg,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(crate) enum DolbyAudio {
    Digital,
    DigitalPlus,
    TrueHd,
}

impl DolbyAudio {
    pub(crate) fn label(self) -> &'static str {
        match self {
            Self::Digital => "Dolby Digital",
            Self::DigitalPlus => "Dolby Digital Plus",
            Self::TrueHd => "Dolby TrueHD",
        }
    }
}

#[derive(Clone, Debug, Default)]
pub struct SourceEvidence {
    pub status: ProbeStatus,
    pub elapsed_us: u64,
    pub bytes: u32,
    pub reads: u32,
    pub videos: u32,
    pub audios: u32,
    pub subtitles: u32,
    /// Zero-based MediaInfo video index; this is not a native engine track ID.
    pub selected_video: Option<u32>,
    pub depth: u32,
    pub width: u32,
    pub height: u32,
    pub pq: bool,
    pub hlg: bool,
    pub dolby_vision: bool,
    pub encrypted: bool,
    pub container: String,
    pub codec: String,
    /// MediaInfo Format from stream zero. No selected or default audio ID.
    pub audio_codec: String,
    pub transfer: String,
    pub primaries: String,
    pub hdr_format: String,
    pub hdr_profile: String,
    pub hdr_compatibility: String,
}

// MediaInfo can report multiple parallel HDR records. Parse the short
// compatibility field once per assessment, without allocating a token list.
#[derive(Default, Clone, Copy)]
struct Compatibility {
    hdr10: bool,
    hdr10_plus: bool,
    hlg: bool,
    sdr: bool,
}

impl Compatibility {
    fn parse(value: &str) -> Self {
        let mut labels = Self::default();
        for field in value.split('/') {
            let field = field.trim();
            let name = field
                .rsplit_once(' ')
                .filter(|(_, suffix)| suffix.eq_ignore_ascii_case("compatible"))
                .map_or(field, |(name, _)| name);
            if name.eq_ignore_ascii_case("HDR10") {
                labels.hdr10 = true;
            } else if name.eq_ignore_ascii_case("HLG") {
                labels.hlg = true;
            } else if name.eq_ignore_ascii_case("SDR") {
                labels.sdr = true;
            } else if name.eq_ignore_ascii_case("HDR10+ Profile A")
                || name.eq_ignore_ascii_case("HDR10+ Profile B")
                || name.eq_ignore_ascii_case("HDR10+")
            {
                labels.hdr10_plus = true;
            }
        }
        labels
    }
}

impl SourceEvidence {
    pub fn timed_out(elapsed_us: u64) -> Self {
        Self { status: ProbeStatus::TimedOut, elapsed_us, ..Self::default() }
    }

    pub(crate) fn has_header(&self) -> bool {
        self.status == ProbeStatus::Observed
            || (self.status == ProbeStatus::Limited
                && (1..=1_048_576).contains(&self.bytes)
                && (1..=16).contains(&self.reads))
    }

    fn known_codec(&self) -> bool {
        matches!(self.codec.as_str(), "HEVC" | "AVC" | "AV1" | "VP9")
    }

    // ST 2094 App 4 alone is insufficient. MediaInfo also uses it for
    // non-HDR10+ records, and can replace the profile with HLG+.
    fn matches_hdr10_plus(&self, labels: Compatibility) -> bool {
        labels.hdr10_plus
            && !labels.sdr
            && !labels.hlg
            && self.pq
            && !self.hlg
            && matches!(self.depth, 10 | 12)
            && self.primaries.eq_ignore_ascii_case("BT.2020")
    }

    pub(crate) fn hdr10_plus_signalled(&self) -> bool {
        let labels = Compatibility::parse(&self.hdr_compatibility);
        self.matches_hdr10_plus(labels) && self.known_codec() && self.qualified_with(labels)
    }

    /// A transfer tag alone does not establish a Dolby Vision fallback.
    /// Identical labels are common across metadata records. Conflicting
    /// compatibility labels cannot establish which base will be decoded.
    pub(crate) fn compatible_base(&self) -> CompatibleBase {
        let labels = Compatibility::parse(&self.hdr_compatibility);
        if self.known_codec() && self.qualified_with(labels) {
            self.base_for(labels)
        } else {
            CompatibleBase::Unconfirmed
        }
    }

    fn base_for(&self, labels: Compatibility) -> CompatibleBase {
        if self.dolby_vision
            && self.hdr_profile.split('/').any(|profile| {
                profile.trim().eq_ignore_ascii_case("dvhe.05")
                    || profile.trim().eq_ignore_ascii_case("dvh1.05")
            })
        {
            return CompatibleBase::Unconfirmed;
        }
        match (labels.hdr10, labels.hlg, labels.sdr) {
            (true, false, false)
                if self.pq
                    && !self.hlg
                    && matches!(self.depth, 10 | 12)
                    && (self.primaries.is_empty() || self.primaries.eq_ignore_ascii_case("BT.2020")) =>
            {
                CompatibleBase::Hdr10
            }
            (false, true, false) if self.dolby_vision && !labels.hdr10_plus => CompatibleBase::Hlg,
            (false, false, true) if self.dolby_vision && !self.hlg && !labels.hdr10_plus => {
                CompatibleBase::Sdr
            }
            _ => CompatibleBase::Unconfirmed,
        }
    }

    pub(crate) fn first_dolby_audio(&self) -> Option<DolbyAudio> {
        if self.audios == 0 || (self.status != ProbeStatus::Observed && !self.qualified_video()) {
            return None;
        }
        // Exact MediaInfo format labels only. A generic MLP label, file
        // extension or track title cannot establish the TrueHD variant.
        match self.audio_codec.trim() {
            "AC-3" => Some(DolbyAudio::Digital),
            "E-AC-3" => Some(DolbyAudio::DigitalPlus),
            "MLP FBA" | "MLP FBA 16-ch" | "TrueHD" | "Dolby TrueHD" => Some(DolbyAudio::TrueHd),
            _ => None,
        }
    }

    pub(crate) fn native_audio_reason(&self) -> Option<&'static str> {
        // The LAV graph reports the active decoder, decoded channels and
        // output channels. Let it break a tie only for a single known stream.
        // Keep the normal worker priority for mixed or captioned sources.
        if self.status != ProbeStatus::Observed
            || self.audios != 1
            || self.subtitles != 0
            || self.videos > 1
            || (self.videos == 1 && !self.qualified_video())
            || !matches!(self.container.as_str(), "Matroska" | "MPEG-4" | "MPEG-TS" | "BDAV")
        {
            return None;
        }
        match self.first_dolby_audio()? {
            DolbyAudio::TrueHd => Some("source-truehd"),
            DolbyAudio::DigitalPlus => Some("source-eac3"),
            DolbyAudio::Digital => None,
        }
    }

    /// A long transport or fragmented stream may never finish indexing inside
    /// 1 MiB. Only use positive, mutually consistent HDR header fields then.
    /// Partial results cannot establish complete track counts or absence of DRM.
    pub fn qualified_video(&self) -> bool {
        self.qualified_with(Compatibility::parse(&self.hdr_compatibility))
    }

    fn qualified_with(&self, labels: Compatibility) -> bool {
        if self.selected_video.is_none_or(|n| self.videos > 0 && n >= self.videos) || (self.pq && self.hlg) {
            return false;
        }
        match self.status {
            ProbeStatus::Observed => true,
            ProbeStatus::Limited => {
                self.has_header()
                    && self.selected_video.is_some_and(|n| n < self.videos)
                    && (self.videos == 1 || self.container == "BDAV")
                    && self.known_codec()
                    && (1..=32768).contains(&self.width)
                    && (1..=32768).contains(&self.height)
                    && matches!(self.depth, 10 | 12)
                    && self.primaries.eq_ignore_ascii_case("BT.2020")
                    && !labels.sdr
                    && ((self.pq && !labels.hlg) || (self.hlg && !labels.hdr10 && !labels.hdr10_plus))
            }
            _ => false,
        }
    }

    pub(crate) fn video_signal(&self) -> Option<VideoSignal> {
        if !self.has_header() || self.selected_video.is_none_or(|n| n >= self.videos && self.videos != 0) {
            return None;
        }
        let labels = Compatibility::parse(&self.hdr_compatibility);
        if !self.qualified_with(labels) || !self.known_codec() {
            // A positive DV flag can rule out an automatic worker fallback
            // even when the header cannot positively qualify a base layer.
            return self.dolby_vision.then_some(VideoSignal::DolbyVision(CompatibleBase::Unconfirmed));
        }
        if self.dolby_vision {
            Some(VideoSignal::DolbyVision(self.base_for(labels)))
        } else if self.hlg {
            Some(VideoSignal::Hlg)
        } else if self.matches_hdr10_plus(labels) {
            Some(VideoSignal::Hdr10Plus)
        } else if self.pq && self.base_for(labels) == CompatibleBase::Hdr10 {
            Some(VideoSignal::Hdr10)
        } else if self.pq {
            Some(VideoSignal::Pq)
        } else {
            None
        }
    }

    /// Map probed container headers into the cross-platform `axle_core::HdrFormat` taxonomy.
    pub fn hdr_format(&self) -> HdrFormat {
        match self.video_signal() {
            None => HdrFormat::Sdr,
            Some(VideoSignal::Hdr10) => HdrFormat::Hdr10,
            Some(VideoSignal::Hdr10Plus) => HdrFormat::Hdr10Plus,
            Some(VideoSignal::Hlg) => HdrFormat::Hlg,
            Some(VideoSignal::Pq) => HdrFormat::PqOnly,
            Some(VideoSignal::DolbyVision(base)) => {
                let dv_base = match base {
                    CompatibleBase::Hdr10 => DolbyVisionBaseLayer::Hdr10,
                    CompatibleBase::Hlg => DolbyVisionBaseLayer::Hlg,
                    CompatibleBase::Sdr => DolbyVisionBaseLayer::Sdr,
                    CompatibleBase::Unconfirmed => DolbyVisionBaseLayer::NoneOrUnconfirmed,
                };
                let profile = DolbyVisionProfile::parse(&self.hdr_profile, dv_base);
                HdrFormat::DolbyVision {
                    profile,
                    base: dv_base,
                    hdr10_plus_companion: self.hdr10_plus_signalled(),
                }
            }
        }
    }

    /// Map probed first-stream audio format into `axle_core::AudioCodec`.
    pub fn audio_standard(&self) -> AudioCodec {
        if self.audios == 0 || (self.status != ProbeStatus::Observed && !self.qualified_video()) {
            return AudioCodec::Unknown;
        }
        AudioCodec::parse_label(&self.audio_codec, "")
    }

    /// Concise standardized HDR / bit-depth / audio badge string for diagnostics and Info UI.
    pub fn standards_summary(&self) -> String {
        let mut parts = Vec::with_capacity(4);
        let hdr = self.hdr_format();
        if self.qualified_video() || hdr.is_dolby_vision() {
            parts.push(hdr.label().to_owned());
            if matches!(self.depth, 8 | 10 | 12) {
                parts.push(format!("{}-bit", self.depth));
            }
            if !self.primaries.is_empty() && !self.primaries.chars().any(char::is_control) {
                parts.push(self.primaries.clone());
            }
        }
        let audio = self.audio_standard();
        if audio != AudioCodec::Unknown {
            parts.push(audio.label().to_owned());
        }
        if parts.is_empty() {
            "Unprobed media".to_owned()
        } else {
            parts.join(" · ")
        }
    }

    /// Values come only from standardized stream fields; never include a media path, URL or title.
    pub fn trace(&self) -> String {
        if self.status != ProbeStatus::Observed && !self.qualified_video() {
            let encryption = if self.has_header() && self.encrypted { "signalled" } else { "unconfirmed" };
            let dv = if matches!(self.video_signal(), Some(VideoSignal::DolbyVision(_))) {
                "signalled"
            } else {
                "unconfirmed"
            };
            return format!(
                "probe={:?} us={} bytes={} reads={} source_facts=unconfirmed output_fidelity=unverified encryption={encryption} dv={dv}",
                self.status, self.elapsed_us, self.bytes, self.reads
            );
        }
        fn tag(value: &str) -> &str {
            // Even a format field can originate in an untrusted container.
            // Do not let it introduce a URL, a path or another log record.
            if value.is_empty()
                || value.len() > 95
                || value.contains(['\\', ':', '=', '?', '@'])
                || value.chars().any(char::is_control)
                || value.split(" / ").any(|part| part.contains('/'))
            {
                "unknown"
            } else {
                value
            }
        }
        let selected = self.selected_video.map_or_else(|| "unknown".to_owned(), |n| n.to_string());
        let depth = if self.depth == 0 { "unknown".to_owned() } else { self.depth.to_string() };
        let base = if Compatibility::parse(&self.hdr_compatibility).hdr10 {
            "HDR10-signalled"
        } else {
            "not-signalled"
        };
        let plus = if self.hdr10_plus_signalled() { "signalled" } else { "unconfirmed" };
        let dolby = match self.first_dolby_audio() {
            Some(DolbyAudio::Digital) => "ac3",
            Some(DolbyAudio::DigitalPlus) => "eac3",
            Some(DolbyAudio::TrueHd) => "truehd",
            None => "unconfirmed",
        };
        format!(
            "probe={:?} us={} bytes={} reads={} container={} video={} audio={} subtitles={} selected={} codec={} audio_codec={} size={}x{} depth={} transfer={} primaries={} hdr={} dv={} profile={} compatibility={} encryption={} hdr10_base={} output_fidelity=unverified probe_scope={} compatible_base={:?} first_audio_dolby={dolby} audio_selection=unverified bitstream=unverified atmos=unverified hdr10_plus={plus} dynamic_metadata_delivery=unverified",
            self.status,
            self.elapsed_us,
            self.bytes,
            self.reads,
            tag(&self.container),
            self.videos,
            self.audios,
            self.subtitles,
            selected,
            tag(&self.codec),
            tag(&self.audio_codec),
            self.width,
            self.height,
            depth,
            tag(&self.transfer),
            tag(&self.primaries),
            tag(&self.hdr_format),
            if self.dolby_vision { "signalled" } else { "not-observed" },
            tag(&self.hdr_profile),
            tag(&self.hdr_compatibility),
            if self.encrypted { "signalled" } else { "not-observed" },
            base,
            if self.status == ProbeStatus::Limited { "bounded-hdr-header" } else { "observed" },
            self.compatible_base()
        )
    }
}

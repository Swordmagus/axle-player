//! Routing consumes the header fields collected by the bounded bridge reader.
#![forbid(unsafe_code)]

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

impl SourceEvidence {
    pub fn timed_out(elapsed_us: u64) -> Self {
        Self { status: ProbeStatus::TimedOut, elapsed_us, ..Self::default() }
    }

    fn declares_base(&self, name: &str) -> bool {
        self.hdr_compatibility.split('/').any(|label| {
            let label = label.trim();
            label.eq_ignore_ascii_case(name)
                || label.rsplit_once(' ').is_some_and(|(base, suffix)| {
                    suffix.eq_ignore_ascii_case("compatible") && base.eq_ignore_ascii_case(name)
                })
        })
    }

    /// A transfer tag alone does not establish a Dolby Vision fallback.
    /// Identical labels are common across metadata records. Conflicting
    /// compatibility labels cannot establish which base will be decoded.
    pub(crate) fn compatible_base(&self) -> CompatibleBase {
        match (self.declares_base("HDR10"), self.declares_base("HLG"), self.declares_base("SDR")) {
            (true, false, false)
                if self.pq
                    && !self.hlg
                    && matches!(self.depth, 10 | 12)
                    && (self.primaries.is_empty() || self.primaries.eq_ignore_ascii_case("BT.2020")) =>
            {
                CompatibleBase::Hdr10
            }
            (false, true, false) if self.dolby_vision => CompatibleBase::Hlg,
            (false, false, true) if self.dolby_vision && !self.hlg => CompatibleBase::Sdr,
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
        if self.selected_video.is_none_or(|n| self.videos > 0 && n >= self.videos) || (self.pq && self.hlg) {
            return false;
        }
        match self.status {
            ProbeStatus::Observed => true,
            ProbeStatus::Limited => {
                self.bytes > 0
                    && self.bytes <= 1_048_576
                    && (1..=16).contains(&self.reads)
                    && self.selected_video.is_some_and(|n| n < self.videos)
                    && (self.videos == 1 || self.container == "BDAV")
                    && matches!(self.codec.as_str(), "HEVC" | "AVC" | "AV1" | "VP9")
                    && (1..=32768).contains(&self.width)
                    && (1..=32768).contains(&self.height)
                    && matches!(self.depth, 10 | 12)
                    && self.primaries.eq_ignore_ascii_case("BT.2020")
                    && ((self.pq && !self.declares_base("HLG") && !self.declares_base("SDR"))
                        || (self.hlg && !self.declares_base("HDR10") && !self.declares_base("SDR")))
            }
            _ => false,
        }
    }

    pub(crate) fn video_signal(&self) -> Option<VideoSignal> {
        if !self.qualified_video() || !matches!(self.codec.as_str(), "HEVC" | "AVC" | "AV1" | "VP9") {
            return None;
        }
        if self.dolby_vision {
            Some(VideoSignal::DolbyVision(self.compatible_base()))
        } else if self.hlg {
            Some(VideoSignal::Hlg)
        } else if self.pq && self.compatible_base() == CompatibleBase::Hdr10 {
            Some(VideoSignal::Hdr10)
        } else if self.pq {
            Some(VideoSignal::Pq)
        } else {
            None
        }
    }

    /// Values come only from standardized stream fields; never include a media path, URL or title.
    pub fn trace(&self) -> String {
        if self.status != ProbeStatus::Observed && !self.qualified_video() {
            return format!(
                "probe={:?} us={} bytes={} reads={} source_facts=unconfirmed output_fidelity=unverified",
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
        let base = if self.declares_base("HDR10") { "HDR10-signalled" } else { "not-signalled" };
        let dolby = match self.first_dolby_audio() {
            Some(DolbyAudio::Digital) => "ac3",
            Some(DolbyAudio::DigitalPlus) => "eac3",
            Some(DolbyAudio::TrueHd) => "truehd",
            None => "unconfirmed",
        };
        format!(
            "probe={:?} us={} bytes={} reads={} container={} video={} audio={} subtitles={} selected={} codec={} audio_codec={} size={}x{} depth={} transfer={} primaries={} hdr={} dv={} profile={} compatibility={} encryption={} hdr10_base={} output_fidelity=unverified probe_scope={} compatible_base={:?} first_audio_dolby={dolby} audio_selection=unverified bitstream=unverified atmos=unverified",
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

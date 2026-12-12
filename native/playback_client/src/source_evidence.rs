use crate::ffi::{mp_probe_open_source, mp_probe_source, wide};
use std::{fs::File, os::windows::io::AsRawHandle, path::Path, time::Instant};

#[repr(C)]
pub(crate) struct SourceProbe {
    available: u32, limited: u32, bytes_read: u32, reads: u32,
    videos: u32, audios: u32, subtitles: u32, selected: u32, depth: u32, width: u32, height: u32,
    pq: u32, hlg: u32, dolby_vision: u32, encrypted: u32,
    container: [u8; 32], codec: [u8; 32], audio_codec: [u8; 32], transfer: [u8; 32], primaries: [u8; 32],
    hdr_format: [u8; 96], hdr_profile: [u8; 96], hdr_compatibility: [u8; 96],
}
const _: () = assert!(std::mem::size_of::<SourceProbe>() == 508);

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub enum ProbeStatus {
    #[default] NotProbed, Observed, Unavailable, Limited, TimedOut,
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

    pub(crate) fn declares_base(&self, name: &str) -> bool {
        self.hdr_compatibility.split('/').any(|label| {
            let label=label.trim();
            label.eq_ignore_ascii_case(name)
                || label.rsplit_once(' ').is_some_and(|(base, suffix)|
                    suffix.eq_ignore_ascii_case("compatible") && base.eq_ignore_ascii_case(name))
        })
    }

    pub(crate) fn hdr10_base(&self) -> bool {
        self.declares_base("HDR10")
    }

    /// A long transport or fragmented stream may never finish indexing inside
    /// 1 MiB. Only use positive, mutually consistent HDR header fields then.
    /// Partial results cannot establish complete track counts or absence of DRM.
    pub fn qualified_video(&self) -> bool {
        if self.selected_video.is_none() || (self.pq && self.hlg) {
            return false;
        }
        match self.status {
            ProbeStatus::Observed => true,
            ProbeStatus::Limited => {
                self.bytes > 0 && self.bytes <= 1_048_576 && (1..=16).contains(&self.reads)
                    && self.selected_video.is_some_and(|n| n < self.videos)
                    && (self.videos == 1 || self.container == "BDAV")
                    && matches!(self.codec.as_str(), "HEVC" | "AVC" | "AV1" | "VP9")
                    && (1..=32768).contains(&self.width) && (1..=32768).contains(&self.height)
                    && matches!(self.depth, 10 | 12)
                    && self.primaries.eq_ignore_ascii_case("BT.2020")
                    && ((self.pq && !self.declares_base("HLG") && !self.declares_base("SDR"))
                        || (self.hlg && !self.hdr10_base() && !self.declares_base("SDR")))
            }
            _ => false,
        }
    }

    pub(crate) fn native_video_reason(&self) -> Option<&'static str> {
        if !self.qualified_video()
            || !matches!(self.codec.as_str(), "HEVC" | "AVC" | "AV1" | "VP9")
        {
            return None;
        }
        if self.dolby_vision && self.declares_base("SDR") && !self.hdr10_base() && !self.hlg {
            Some("source-dolby-vision-sdr-base")
        } else if self.dolby_vision && !self.hdr10_base() && !self.hlg && !self.declares_base("HLG") {
            Some("source-dolby-vision-no-declared-fallback")
        } else if self.dolby_vision { Some("source-dolby-vision") }
        else if self.hlg { Some("source-hlg") }
        else if self.pq && self.hdr10_base() { Some("source-hdr10") }
        else if self.pq { Some("source-pq") }
        else { None }
    }

    /// Values come only from standardized stream fields; never include a media path, URL or title.
    pub fn trace(&self) -> String {
        if self.status != ProbeStatus::Observed && !self.qualified_video() {
            return format!("probe={:?} us={} bytes={} reads={} source_facts=unconfirmed output_fidelity=unverified",
                self.status, self.elapsed_us, self.bytes, self.reads);
        }
        fn tag(value: &str) -> &str { if value.is_empty() { "unknown" } else { value } }
        let selected=self.selected_video.map_or_else(|| "unknown".to_owned(), |n| n.to_string());
        let depth=if self.depth==0 { "unknown".to_owned() } else { self.depth.to_string() };
        let base=if self.hdr10_base() { "HDR10-signalled" } else { "not-signalled" };
        format!("probe={:?} us={} bytes={} reads={} container={} video={} audio={} subtitles={} selected={} codec={} audio_codec={} size={}x{} depth={} transfer={} primaries={} hdr={} dv={} profile={} compatibility={} encryption={} hdr10_base={} output_fidelity=unverified probe_scope={}",
            self.status,self.elapsed_us,self.bytes,self.reads,tag(&self.container),self.videos,self.audios,
            self.subtitles,selected,tag(&self.codec),tag(&self.audio_codec),self.width,self.height,depth,
            tag(&self.transfer),tag(&self.primaries),tag(&self.hdr_format),
            if self.dolby_vision { "signalled" } else { "not-observed" },tag(&self.hdr_profile),tag(&self.hdr_compatibility),
            if self.encrypted { "signalled" } else { "not-observed" },base,
            if self.status == ProbeStatus::Limited { "bounded-hdr-header" } else { "observed" })
    }
}

/// Worker-thread only. The native reader supplies at most 16 chunks / 1 MiB to
/// MediaInfo. The shell also bounds its wait independently of OS disk latency.
pub fn probe_local(runtime: &Path, path: &Path) -> SourceEvidence {
    inspect(runtime, path, None)
}

/// Probe an already opened synchronous file. Position changes during inspection.
/// Keep the file alive until the native reader returns, including cancellation.
pub fn probe_open_local(runtime: &Path, path: &Path, file: &mut File) -> SourceEvidence {
    inspect(runtime, path, Some(file))
}

fn inspect(runtime: &Path, path: &Path, file: Option<&mut File>) -> SourceEvidence {
    let started=Instant::now();
    // All fields are integer counters or fixed-size byte arrays.
    let mut raw: SourceProbe = unsafe { std::mem::zeroed() };
    if let (Ok(runtime), Ok(path)) = (wide(runtime), wide(path)) {
        unsafe {
            match file {
                Some(file) => mp_probe_open_source(runtime.as_ptr(), path.as_ptr(), file.as_raw_handle(), &mut raw),
                None => mp_probe_source(runtime.as_ptr(), path.as_ptr(), &mut raw),
            }
        }
    }
    fn field(bytes: &[u8]) -> String {
        let len=bytes.iter().position(|&b| b==0).unwrap_or(bytes.len());
        String::from_utf8_lossy(&bytes[..len]).into_owned()
    }
    SourceEvidence {
        status: if raw.limited!=0 {ProbeStatus::Limited} else if raw.available!=0 {ProbeStatus::Observed} else {ProbeStatus::Unavailable},
        elapsed_us: started.elapsed().as_micros() as u64,
        bytes:raw.bytes_read,reads:raw.reads,videos:raw.videos,audios:raw.audios,subtitles:raw.subtitles,
        selected_video:raw.selected.checked_sub(1),depth:raw.depth,width:raw.width,height:raw.height,
        pq:raw.pq!=0,hlg:raw.hlg!=0,dolby_vision:raw.dolby_vision!=0,encrypted:raw.encrypted!=0,
        container:field(&raw.container),codec:field(&raw.codec),audio_codec:field(&raw.audio_codec),
        transfer:field(&raw.transfer),primaries:field(&raw.primaries),hdr_format:field(&raw.hdr_format),
        hdr_profile:field(&raw.hdr_profile),hdr_compatibility:field(&raw.hdr_compatibility),
    }
}

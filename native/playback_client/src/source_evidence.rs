use crate::ffi::{mp_probe_open_source, mp_probe_source, wide};
use std::{
    fs::File,
    mem::{align_of, offset_of, size_of},
    os::windows::io::AsRawHandle,
    path::Path,
    time::Instant,
};

#[repr(C)]
pub(crate) struct SourceProbe {
    available: u32,
    limited: u32,
    bytes_read: u32,
    reads: u32,
    videos: u32,
    audios: u32,
    subtitles: u32,
    selected: u32,
    depth: u32,
    width: u32,
    height: u32,
    pq: u32,
    hlg: u32,
    dolby_vision: u32,
    encrypted: u32,
    container: [u8; 32],
    codec: [u8; 32],
    audio_codec: [u8; 32],
    transfer: [u8; 32],
    primaries: [u8; 32],
    hdr_format: [u8; 96],
    hdr_profile: [u8; 96],
    hdr_compatibility: [u8; 96],
}

// Compile-time ABI checks matching `SourceProbe` in `ui_gpui/bridge.h` (`BUG-005`).
const _: () = {
    assert!(size_of::<SourceProbe>() == 508);
    assert!(align_of::<SourceProbe>() == 4);
    assert!(offset_of!(SourceProbe, container) == 60);
    assert!(offset_of!(SourceProbe, hdr_format) == 220);
    assert!(offset_of!(SourceProbe, hdr_compatibility) == 412);
};

#[path = "source_evidence/signals.rs"]
mod signals;
pub use signals::{ProbeStatus, SourceEvidence};
pub(crate) use signals::{CompatibleBase, VideoSignal};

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
    let started = Instant::now();
    // SAFETY: the C probe layout contains only integer counters and fixed
    // byte arrays, for which zero is the valid unavailable observation.
    let mut raw: SourceProbe = unsafe { std::mem::zeroed() };
    if let (Ok(runtime), Ok(path)) = (wide(runtime), wide(path)) {
        // SAFETY: both UTF-16 buffers are nul terminated. The supplied file
        // remains exclusively borrowed for the call, and no handle transfers.
        // The bridge initializes at most one repr(C) probe and retains nothing.
        unsafe {
            match file {
                Some(file) => mp_probe_open_source(
                    runtime.as_ptr(),
                    path.as_ptr(),
                    file.as_raw_handle(),
                    &mut raw,
                ),
                None => mp_probe_source(runtime.as_ptr(), path.as_ptr(), &mut raw),
            }
        }
    }
    fn field(bytes: &[u8]) -> String {
        let len = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
        String::from_utf8_lossy(&bytes[..len]).into_owned()
    }
    SourceEvidence {
        status: if raw.limited != 0 {
            ProbeStatus::Limited
        } else if raw.available != 0 {
            ProbeStatus::Observed
        } else {
            ProbeStatus::Unavailable
        },
        elapsed_us: started.elapsed().as_micros() as u64,
        bytes: raw.bytes_read,
        reads: raw.reads,
        videos: raw.videos,
        audios: raw.audios,
        subtitles: raw.subtitles,
        selected_video: raw.selected.checked_sub(1),
        depth: raw.depth,
        width: raw.width,
        height: raw.height,
        pq: raw.pq != 0,
        hlg: raw.hlg != 0,
        dolby_vision: raw.dolby_vision != 0,
        encrypted: raw.encrypted != 0,
        container: field(&raw.container),
        codec: field(&raw.codec),
        audio_codec: field(&raw.audio_codec),
        transfer: field(&raw.transfer),
        primaries: field(&raw.primaries),
        hdr_format: field(&raw.hdr_format),
        hdr_profile: field(&raw.hdr_profile),
        hdr_compatibility: field(&raw.hdr_compatibility),
    }
}

//! Source eligibility for the native engines shipped with this player.
#![forbid(unsafe_code)]

use crate::Engine;
pub use crate::output_evidence::OutputEvidence;
use crate::source_evidence::{CompatibleBase, VideoSignal};
pub use crate::source_evidence::{ProbeStatus, SourceEvidence, probe_local, probe_open_local};
use std::path::Path;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SourceKind {
    Local,
    Dvd,
    SharedDvd,
    UnsupportedDvd,
    BluRay,
    Vcd,
    AudioCd,
    Capture,
    Address,
    Share,
}

impl SourceKind {
    /// An explicit optical/capture command may require the worker even when
    /// the saved preference for ordinary files is different. An engine change
    /// for the current source still has to pass the normal eligibility gates.
    pub fn open_pin(self, pin: Option<Engine>) -> Option<Engine> {
        if matches!(self, Self::BluRay | Self::Vcd | Self::AudioCd | Self::Capture) {
            pin.filter(|&engine| self.accepts(engine))
        } else {
            pin
        }
    }

    /// Mirror the grammar of disc_input.h. The native layer still checks
    /// the physical drive type and opens the selected track.
    fn optical(drive: &[u8], kind: Self) -> Self {
        let [letter, b':', b'/', tail @ ..] = drive else {
            return Self::UnsupportedDvd;
        };
        let track = kind == Self::AudioCd
            && tail
                .strip_prefix(b"?track=")
                .is_some_and(|digits| matches!(digits, [b'1'..=b'9'] | [b'1'..=b'9', b'0'..=b'9']));
        if letter.is_ascii_alphabetic() && (tail.is_empty() || track) { kind } else { Self::UnsupportedDvd }
    }

    pub fn of(path: &Path, disc: bool) -> Self {
        let b = path.as_os_str().as_encoded_bytes();
        let slash = |c: u8| matches!(c, b'/' | b'\\');
        if !disc && matches!(b, b"dshow://" | b"screen://" | b"axle-preview:camera" | b"axle-preview:desktop")
        {
            return Self::Capture;
        }
        if disc {
            for (prefix, kind) in [
                (b"vcd:///".as_slice(), Self::Vcd),
                (b"svcd:///".as_slice(), Self::Vcd),
                (b"cdda:///".as_slice(), Self::AudioCd),
            ] {
                if let Some(drive) = b.strip_prefix(prefix) {
                    return Self::optical(drive, kind);
                }
            }
            let local = b.strip_prefix(b"\\\\?\\").unwrap_or(b);
            let rest = match local {
                [drive, b':', rest @ ..] if drive.is_ascii_alphabetic() => rest,
                _ => local,
            };
            if b.is_empty() || b.contains(&0) || rest.contains(&b':') {
                return Self::UnsupportedDvd;
            }
        }
        // Disc roots are normalized by the picker. An ordinary .m2ts or
        // index.bdmv opened as a file never requests a menu implicitly.
        let disc_marker =
            |path: &Path| path.file_name().is_some_and(|name| name.eq_ignore_ascii_case("BDMV"));
        let index = disc && path.file_name().is_some_and(|name| name.eq_ignore_ascii_case("index.bdmv"));
        if index && !path.parent().is_some_and(disc_marker) {
            return Self::UnsupportedDvd;
        }
        let bluray = disc && (index || disc_marker(path));
        if b.len() >= 2 && slash(b[0]) && slash(b[1]) {
            let local_drive = b.len() >= 7
                && b[2] == b'?'
                && slash(b[3])
                && b[4].is_ascii_alphabetic()
                && b[5] == b':'
                && slash(b[6]);
            if !local_drive {
                if !disc {
                    return Self::Share;
                }
                if bluray {
                    return Self::UnsupportedDvd;
                }
                let mut parts = b[2..].split(|&c| slash(c));
                let mut server = parts.next().unwrap_or_default();
                if server == b"?" && parts.next().is_some_and(|p| p.eq_ignore_ascii_case(b"UNC")) {
                    server = parts.next().unwrap_or_default();
                }
                // UrlCreateFromPathW drops a localhost authority. Device paths
                // are also unsuitable for the folder-to-DVD URI conversion.
                return if server.is_empty()
                    || server == b"."
                    || server == b"?"
                    || server.eq_ignore_ascii_case(b"localhost")
                {
                    Self::UnsupportedDvd
                } else {
                    Self::SharedDvd
                };
            }
        }
        if bluray {
            return Self::BluRay;
        }
        if disc {
            return Self::Dvd;
        }
        if let Some(n) = b.windows(3).position(|part| part == b"://")
            && n >= 2
            && b[0].is_ascii_alphabetic()
            && b[..n].iter().all(|v| v.is_ascii_alphanumeric() || b"+-.".contains(v))
        {
            return Self::Address;
        }
        Self::Local
    }

    pub fn accepts(self, engine: Engine) -> bool {
        match self {
            Self::Local => true,
            Self::Dvd => engine != Engine::Mpc,
            Self::Address | Self::SharedDvd | Self::BluRay | Self::Vcd | Self::AudioCd | Self::Capture => {
                engine == Engine::Vlc
            }
            Self::UnsupportedDvd => false,
            Self::Share => engine != Engine::MpcNative,
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct Route {
    pub engine: Engine,
    pub alternative: Option<Engine>,
    pub reason: &'static str,
}

impl Route {
    /// Only installed, distinct, eligible engines count as launch candidates.
    /// The controller can try the alternative after a typed startup failure.
    /// The external compatibility player is never a silent third attempt.
    pub fn order(self) -> impl Iterator<Item = Engine> {
        std::iter::once(self.engine).chain(self.alternative.filter(|e| *e != self.engine))
    }

    pub fn explanation(self, active: Engine) -> &'static str {
        if self.alternative == Some(active) {
            return "the first playback host could not start";
        }
        match self.reason {
            "explicit" => "selected in Settings",
            "source-hdr10" => "the source declares an HDR10 base",
            "source-hdr10-plus" => "the source signals HDR10+ dynamic metadata",
            "source-hdr-on-sdr" => "HDR source on a Windows SDR output",
            "source-pq" => "the source declares PQ transfer",
            "source-hlg" => "the source declares HLG transfer",
            "source-dolby-vision" => "the source declares Dolby Vision",
            "source-dolby-vision-sdr-base" => "Dolby Vision with an SDR-compatible base",
            "source-dolby-vision-no-declared-fallback" => "Dolby Vision without a confirmed compatible base",
            "source-truehd" => "the source signals a single Dolby TrueHD stream",
            "source-eac3" => "the source signals a single Dolby Digital Plus stream",
            "media-address" => "network address",
            "network-share" => "network share",
            "authored-dvd" => "local DVD folder",
            "authored-dvd-share" => "shared DVD folder",
            "bluray-menu" => "only VLC handles Blu-ray menus in this package",
            "video-cd" => "only VLC handles VCD and SVCD in this package",
            "audio-cd" => "only VLC handles audio CDs in this package",
            "capture" => "only VLC handles live capture in this package",
            "available-package-engine" => "available in this package",
            _ => "default for this source",
        }
    }
}

pub fn select(source: SourceKind, pinned: Option<Engine>, installed: &[Engine]) -> Option<Route> {
    select_with(source, pinned, installed, &SourceEvidence::default())
}

pub fn select_with(
    source: SourceKind,
    pinned: Option<Engine>,
    installed: &[Engine],
    evidence: &SourceEvidence,
) -> Option<Route> {
    select_for_output(source, pinned, installed, evidence, OutputEvidence::default())
}

pub fn select_for_output(
    source: SourceKind,
    pinned: Option<Engine>,
    installed: &[Engine],
    evidence: &SourceEvidence,
    output: OutputEvidence,
) -> Option<Route> {
    assess(source, pinned, installed, evidence, output).route
}

/// A decision contains only policy results. It neither opens media nor records
/// success. The controller owns startup, generation checks and retirement.
#[derive(Clone, Copy, Debug)]
pub struct Assessment {
    pub route: Option<Route>,
    candidates: [(Engine, Qualification); Engine::ALL.len()],
    blocked: Option<Block>,
}

#[derive(Clone, Copy, Debug)]
enum Block {
    Protected(&'static str),
    NoCompatibleBase,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum Qualification {
    Absent,
    UnsupportedSource,
    Protected,
    NotSelected,
    ManualOnly,
    NoCompatibleBase,
    Eligible,
}

impl Qualification {
    fn code(self) -> &'static str {
        match self {
            Self::Absent => "absent",
            Self::UnsupportedSource => "unsupported-source",
            Self::Protected => "protected",
            Self::NotSelected => "not-selected",
            Self::ManualOnly => "manual-only",
            Self::NoCompatibleBase => "no-compatible-base",
            Self::Eligible => "eligible",
        }
    }
}

impl Assessment {
    pub fn block_code(self) -> Option<&'static str> {
        Some(match self.blocked? {
            Block::Protected(_) => "protected-source",
            Block::NoCompatibleBase => "no-compatible-base",
        })
    }

    pub fn block_reason(self) -> Option<&'static str> {
        Some(match self.blocked? {
            Block::Protected(note) => note,
            Block::NoCompatibleBase => {
                "No compatible Dolby Vision base was confirmed. Automatic playback requires the native MPC engine."
            }
        })
    }

    pub fn trace(self) -> String {
        let mut text = String::from("policy=axle-windows/3 qualify=");
        for (i, (engine, gate)) in self.candidates.into_iter().enumerate() {
            if i != 0 {
                text.push(',');
            }
            text.push_str(engine.id());
            text.push(':');
            text.push_str(gate.code());
        }
        let limit = self.route.map_or(0, |r| r.order().count());
        text.push_str(&format!(" attempt_limit={limit} validation=unattempted"));
        text
    }
}

/// The xD access, qualification and ordering phases for the actual Windows
/// package. No synthetic resource scores. Work is bounded by three engines
/// and the already collected headers, independent of media file length.
pub fn assess(
    source: SourceKind,
    pinned: Option<Engine>,
    installed: &[Engine],
    evidence: &SourceEvidence,
    output: OutputEvidence,
) -> Assessment {
    use Engine::*;
    let automatic_file = source == SourceKind::Local && pinned.is_none();
    let protected = if automatic_file { evidence.automatic_block_reason() } else { None };
    let video = if automatic_file { evidence.video_signal() } else { None };
    // Without an explicitly compatible base, PQ or HLG alone cannot qualify
    // the worker's conversion. Native MPC can interpret DV side data.
    let dv_only = video == Some(VideoSignal::DolbyVision(CompatibleBase::Unconfirmed));
    let candidates = Engine::ALL.map(|engine| {
        use Qualification::*;
        let gate = if !installed.contains(&engine) {
            Absent
        } else if !source.accepts(engine) {
            UnsupportedSource
        } else if protected.is_some() {
            Protected
        } else if pinned.is_some_and(|pin| pin != engine) {
            NotSelected
        } else if pinned.is_none() && engine == Mpc {
            ManualOnly
        } else if dv_only && engine == Vlc {
            NoCompatibleBase
        } else {
            Eligible
        };
        (engine, gate)
    });
    let (preferred, reason) = match (pinned, source) {
        (Some(engine), _) => (engine, "explicit"),
        (_, SourceKind::Local) => match video {
            Some(VideoSignal::DolbyVision(CompatibleBase::Unconfirmed)) => {
                (MpcNative, "source-dolby-vision-no-declared-fallback")
            }
            Some(VideoSignal::DolbyVision(CompatibleBase::Sdr)) => {
                (if output.sdr_709() { Vlc } else { MpcNative }, "source-dolby-vision-sdr-base")
            }
            Some(_) if output.sdr_709() => (Vlc, "source-hdr-on-sdr"),
            Some(VideoSignal::DolbyVision(_)) => (MpcNative, "source-dolby-vision"),
            Some(VideoSignal::Hdr10Plus) => (MpcNative, "source-hdr10-plus"),
            Some(VideoSignal::Hdr10) => (MpcNative, "source-hdr10"),
            Some(VideoSignal::Hlg) => (MpcNative, "source-hlg"),
            Some(VideoSignal::Pq) => (MpcNative, "source-pq"),
            None => match evidence.native_audio_reason() {
                Some(reason) => (MpcNative, reason),
                None => (Vlc, "ordinary-local"),
            },
        },
        (_, SourceKind::Dvd) => (MpcNative, "authored-dvd"),
        (_, SourceKind::SharedDvd) => (Vlc, "authored-dvd-share"),
        (_, SourceKind::UnsupportedDvd) => (Vlc, "unsupported"),
        (_, SourceKind::BluRay) => (Vlc, "bluray-menu"),
        (_, SourceKind::Vcd) => (Vlc, "video-cd"),
        (_, SourceKind::AudioCd) => (Vlc, "audio-cd"),
        (_, SourceKind::Capture) => (Vlc, "capture"),
        (_, SourceKind::Address) => (Vlc, "media-address"),
        (_, SourceKind::Share) => (Vlc, "network-share"),
    };
    let mut eligible = candidates
        .into_iter()
        .filter_map(|(engine, gate)| (gate == Qualification::Eligible).then_some(engine));
    let route = eligible.next().map(|first| {
        let second = eligible.next();
        let (engine, alternative) =
            if second == Some(preferred) { (preferred, Some(first)) } else { (first, second) };
        Route {
            engine,
            alternative,
            reason: if engine == preferred { reason } else { "available-package-engine" },
        }
    });
    let blocked =
        protected.map(Block::Protected).or((dv_only && route.is_none()).then_some(Block::NoCompatibleBase));
    Assessment { route, candidates, blocked }
}

#[cfg(test)]
mod tests {
    use super::*;
    use Engine::*;

    #[test]
    fn source_trace_keeps_duplicate_compatibility_labels_without_path_or_log_injection() {
        let evidence = SourceEvidence {
            status: ProbeStatus::Observed,
            codec: "HEVC\r\nroute result=pass".into(),
            hdr_format: "https://media.example/login?private".into(),
            audio_codec: r"C:\Users\private".into(),
            container: "/home/private".into(),
            hdr_compatibility: "HDR10 / HDR10".into(),
            ..Default::default()
        };
        let trace = evidence.trace();
        assert!(trace.contains("compatibility=HDR10 / HDR10"));
        assert!(!trace.contains("private"));
        assert!(!trace.contains("result=pass"));
        assert_eq!(trace.lines().count(), 1);
    }

    #[test]
    fn worker_only_commands_override_file_preferences_without_weakening_a_pin() {
        for (name, disc, kind) in [
            (r"C:\Films\L'été #1\BDMV\", true, SourceKind::BluRay),
            (r"\\?\C:\Films\bdmv\INDEX.BDMV", true, SourceKind::BluRay),
            ("vcd:///D:/", true, SourceKind::Vcd),
            ("svcd:///d:/", true, SourceKind::Vcd),
            ("cdda:///E:/", true, SourceKind::AudioCd),
            ("cdda:///E:/?track=1", true, SourceKind::AudioCd),
            ("cdda:///E:/?track=99", true, SourceKind::AudioCd),
            ("axle-preview:camera", false, SourceKind::Capture),
            ("axle-preview:desktop", false, SourceKind::Capture),
            ("dshow://", false, SourceKind::Capture),
            ("screen://", false, SourceKind::Capture),
        ] {
            assert_eq!(SourceKind::of(Path::new(name), disc), kind, "{name}");
            for pin in [None, Some(MpcNative), Some(Mpc)] {
                let open = kind.open_pin(pin);
                assert_eq!(open, None);
                let route = select(kind, open, &Engine::ALL).unwrap();
                assert_eq!((route.engine, route.alternative), (Vlc, None));
                assert!(route.explanation(Vlc).contains("only VLC"));
                assert!(select(kind, open, &[Mpc, MpcNative]).is_none());
                assert_eq!(select(kind, pin, &Engine::ALL).is_some(), pin.is_none());
            }
            assert_eq!(kind.open_pin(Some(Vlc)), Some(Vlc));
        }
        for kind in [SourceKind::Local, SourceKind::Address, SourceKind::Dvd, SourceKind::Share] {
            assert_eq!(kind.open_pin(Some(MpcNative)), Some(MpcNative));
        }
        assert_eq!(SourceKind::of(Path::new(r"C:\Films\BDMV\STREAM\00001.m2ts"), false), SourceKind::Local);
        assert_eq!(SourceKind::of(Path::new(r"C:\Films\BDMV\index.bdmv"), false), SourceKind::Local);
    }

    #[test]
    fn malformed_discs_do_not_fall_through_to_the_dvd_navigator() {
        for path in [
            r"\\server\media\BDMV",
            r"\\?\UNC\server\media\BDMV\index.bdmv",
            r"C:\Films\index.bdmv",
            "C:\\A\0\\BDMV",
            "",
            "bluray:///C:/",
            "cdda:///E:/?track=0",
            "cdda:///E:/?track=00",
            "cdda:///E:/?track=01",
            "cdda:///E:/?track=100",
            "cdda:///E:/?track=a",
            "cdda:///E:/?track=1&other=1",
            "cdda:///E:foo",
            "cdda:///E:/other",
            "cdda:///E:/?track=1\0",
            "vcd:///E:/?track=1",
            "vcd:///1:/",
            "svcd:///D:/extra",
            "vcd:/D:/",
            "VCD:///D:/",
            "cdda://server/share",
            "dshow://",
            "axle-preview:camera",
            "screen://",
            "https://host/BDMV",
        ] {
            let source = SourceKind::of(Path::new(path), true);
            assert_eq!(source, SourceKind::UnsupportedDvd, "{path:?}");
            assert!(select(source, None, &Engine::ALL).is_none());
        }
        for path in
            ["dshow://device", "screen://?option=1", "axle-preview:camera-extra", "axle-preview:desktop\0"]
        {
            assert_ne!(SourceKind::of(Path::new(path), false), SourceKind::Capture);
        }
    }

    #[test]
    fn assessment_logs_eligibility_before_attempts_and_separates_blockers() {
        let mut video = SourceEvidence {
            status: ProbeStatus::Observed,
            selected_video: Some(0),
            videos: 1,
            depth: 10,
            codec: "HEVC".into(),
            dolby_vision: true,
            pq: true,
            ..Default::default()
        };
        let display = OutputEvidence::from_windows(Some((0, 8, 0, 0)));
        let missing = assess(SourceKind::Local, None, &[Vlc, Mpc], &video, display);
        assert!(missing.route.is_none());
        assert_eq!(missing.block_code(), Some("no-compatible-base"));
        assert!(missing.block_reason().unwrap().contains("native MPC"));
        assert!(missing.trace().contains("vlc:no-compatible-base,directshow:absent,mpc:manual-only"));
        assert!(missing.trace().contains("attempt_limit=0 validation=unattempted"));
        video.encrypted = true;
        let protected = assess(SourceKind::Local, None, &Engine::ALL, &video, display);
        assert!(protected.route.is_none());
        assert_eq!(protected.block_code(), Some("protected-source"));
        assert!(protected.trace().contains("vlc:protected,directshow:protected,mpc:protected"));
        let explicit = assess(SourceKind::Local, Some(Mpc), &Engine::ALL, &video, display);
        assert_eq!(explicit.route.unwrap().engine, Mpc);
        assert!(explicit.trace().contains("attempt_limit=1"));
        let disc = assess(SourceKind::Dvd, None, &Engine::ALL, &video, display);
        assert_eq!(disc.block_code(), None);
        assert!(disc.trace().contains("vlc:eligible,directshow:eligible,mpc:unsupported-source"));
        assert!(disc.trace().contains("attempt_limit=2"));
        assert!(disc.route.unwrap().explanation(Vlc).contains("could not start"));
    }

    #[test]
    fn dynamic_metadata_needs_a_matching_profile_transfer_and_pixel_format() {
        let hdr = OutputEvidence::from_windows(Some((12, 10, 1, 1)));
        let sdr = OutputEvidence::from_windows(Some((0, 8, 1, 0)));
        let video = SourceEvidence {
            status: ProbeStatus::Limited,
            bytes: 1_048_576,
            reads: 16,
            selected_video: Some(0),
            videos: 1,
            codec: "HEVC".into(),
            width: 3840,
            height: 2160,
            depth: 10,
            primaries: "BT.2020".into(),
            pq: true,
            hdr_format: "SMPTE ST 2094 App 4 / SMPTE ST 2086".into(),
            hdr_compatibility: "HDR10+ Profile B / HDR10".into(),
            ..Default::default()
        };
        let choose = |e: &SourceEvidence, output| {
            select_for_output(SourceKind::Local, None, &Engine::ALL, e, output).unwrap()
        };
        for (depth, label) in [(10, "HDR10+ Profile A"), (12, "HDR10+ Profile B / HDR10")] {
            let source = SourceEvidence { depth, hdr_compatibility: label.into(), ..video.clone() };
            let route = choose(&source, hdr);
            assert_eq!(route.order().collect::<Vec<_>>(), [MpcNative, Vlc]);
            assert_eq!(route.reason, "source-hdr10-plus");
            assert!(route.explanation(route.engine).contains("HDR10+"));
            assert_eq!(choose(&source, sdr).engine, Vlc);
            let single = select_for_output(SourceKind::Local, None, &[Vlc, Mpc], &source, hdr).unwrap();
            assert_eq!((single.engine, single.alternative), (Vlc, None));
            assert_eq!(single.reason, "available-package-engine");
            assert!(source.trace().contains("hdr10_plus=signalled"));
            for engine in Engine::ALL {
                let note = source.presentation(engine, hdr);
                assert!(note.contains("HDR10+") && note.contains("dynamic metadata delivery is unverified"));
                assert_eq!(note.contains("more than 10 bits"), depth == 12);
            }
        }
        for (depth, primaries, label) in [
            (8, "BT.2020", "HDR10+ Profile A"),
            (10, "BT.709", "HDR10+ Profile B"),
            (10, "BT.2020", "HDR10+ Profile B2"),
            (10, "BT.2020", "HDR10+ Profile B / HLG"),
            (10, "BT.2020", "HDR10"),
            (10, "BT.2020", ""),
        ] {
            let other = SourceEvidence {
                depth,
                primaries: primaries.into(),
                hdr_compatibility: label.into(),
                status: ProbeStatus::Observed,
                ..video.clone()
            };
            assert_ne!(choose(&other, hdr).reason, "source-hdr10-plus");
            assert!(!other.presentation(MpcNative, hdr).contains("HDR10+"));
        }
        let hlg = SourceEvidence { pq: false, hlg: true, hdr_compatibility: "HLG+".into(), ..video };
        assert_eq!(choose(&hlg, hdr).reason, "source-hlg");
        assert!(!hlg.presentation(MpcNative, hdr).contains("HDR10+"));
        assert!(hlg.presentation(MpcNative, hdr).contains("HLG-to-PQ"));
        assert!(hlg.presentation(Vlc, sdr).contains("10-bit source"));
    }

    #[test]
    fn uncertain_dolby_headers_cannot_authorize_automatic_worker_fallback() {
        let hdr = OutputEvidence::from_windows(Some((12, 10, 1, 1)));
        let dv = SourceEvidence {
            status: ProbeStatus::Observed,
            bytes: 65_536,
            reads: 1,
            selected_video: Some(0),
            videos: 1,
            codec: "HEVC".into(),
            depth: 10,
            pq: true,
            dolby_vision: true,
            hdr_profile: "dvhe.08".into(),
            hdr_compatibility: "HDR10".into(),
            ..Default::default()
        };
        for other in [
            SourceEvidence { hlg: true, ..dv.clone() },
            SourceEvidence { hdr_profile: "dvhe.05 / ".into(), ..dv.clone() },
            SourceEvidence { codec: String::new(), ..dv.clone() },
            SourceEvidence { status: ProbeStatus::Limited, ..dv.clone() },
        ] {
            let decision = assess(SourceKind::Local, None, &Engine::ALL, &other, hdr);
            assert_eq!(decision.route.unwrap().order().collect::<Vec<_>>(), [MpcNative]);
            assert!(other.presentation(MpcNative, hdr).contains("No compatible"));
            assert_eq!(
                assess(SourceKind::Local, None, &[Vlc], &other, hdr).block_code(),
                Some("no-compatible-base")
            );
            assert!(select_with(SourceKind::Local, Some(Vlc), &[Vlc], &other).is_some());
        }
        let dual = SourceEvidence {
            hdr_compatibility: "HDR10 / HDR10+ Profile B".into(),
            primaries: "BT.2020".into(),
            ..dv
        };
        assert_eq!(
            select_with(SourceKind::Local, None, &Engine::ALL, &dual).unwrap().reason,
            "source-dolby-vision"
        );
        assert!(dual.presentation(MpcNative, hdr).contains("HDR10+"));
    }

    #[test]
    fn encryption_is_independent_of_video_qualification_on_a_bounded_read() {
        let audio = SourceEvidence {
            status: ProbeStatus::Limited,
            bytes: 4096,
            reads: 1,
            audios: 1,
            encrypted: true,
            ..Default::default()
        };
        assert!(!audio.qualified_video());
        assert!(audio.trace().contains("encryption=signalled"));
        assert!(select_with(SourceKind::Local, None, &Engine::ALL, &audio).is_none());
        for (reads, bytes) in [(0, 0), (17, 4096), (1, 1_048_577)] {
            let invalid = SourceEvidence { reads, bytes, ..audio.clone() };
            assert!(invalid.automatic_block_reason().is_none());
        }
    }

    #[test]
    fn hdr_output_takes_priority_over_a_known_dolby_audio_track() {
        let mut video = SourceEvidence {
            status: ProbeStatus::Observed,
            selected_video: Some(0),
            videos: 1,
            codec: "HEVC".into(),
            depth: 12,
            pq: true,
            container: "Matroska".into(),
            hdr_compatibility: "HDR10 compatible".into(),
            primaries: "BT.2020".into(),
            audios: 1,
            audio_codec: "E-AC-3".into(),
            ..Default::default()
        };
        let sdr = OutputEvidence::from_windows(Some((0, 8, 1, 0)));
        let hdr = OutputEvidence::from_windows(Some((12, 10, 1, 1)));
        let choose = |e: &SourceEvidence, display| {
            assess(SourceKind::Local, None, &Engine::ALL, e, display).route.unwrap()
        };
        assert_eq!(choose(&video, sdr).engine, Vlc);
        assert_eq!(choose(&video, hdr).reason, "source-hdr10");
        assert!(video.presentation(MpcNative, hdr).contains("more than 10 bits"));
        assert!(video.trace().contains("audio_selection=unverified bitstream=unverified atmos=unverified"));
        video.pq = false;
        video.hdr_compatibility.clear();
        assert_eq!(choose(&video, sdr).reason, "source-eac3");
        video.subtitles = 1;
        assert_eq!(choose(&video, sdr).reason, "ordinary-local");
    }

    #[test]
    fn dolby_only_has_no_automatic_vlc_fallback_even_with_a_transfer_tag() {
        let mut video = SourceEvidence {
            status: ProbeStatus::Observed,
            selected_video: Some(0),
            videos: 1,
            codec: "HEVC".into(),
            dolby_vision: true,
            depth: 10,
            pq: true,
            hdr_profile: "dvhe.05".into(),
            ..Default::default()
        };
        for (compatibility, hlg) in [
            ("", false),
            ("", true),
            ("HDR10 / SDR", false),
            ("HDR10 / HLG", false),
            ("HDR10+ compatible", false),
        ] {
            video.pq = !hlg;
            video.hlg = hlg;
            video.hdr_compatibility = compatibility.into();
            let route = select_with(SourceKind::Local, None, &Engine::ALL, &video).unwrap();
            assert_eq!(route.order().collect::<Vec<_>>(), [MpcNative]);
            assert!(select_with(SourceKind::Local, None, &[Vlc], &video).is_none());
            assert_eq!(select_with(SourceKind::Local, Some(Vlc), &[Vlc], &video).unwrap().engine, Vlc);
            assert!(video.presentation(MpcNative, OutputEvidence::default()).contains("No compatible"));
        }
    }

    #[test]
    fn contradictory_colour_and_depth_do_not_promise_hdr10() {
        let mut video = SourceEvidence {
            status: ProbeStatus::Observed,
            selected_video: Some(0),
            videos: 1,
            codec: "HEVC".into(),
            pq: true,
            depth: 8,
            hdr_compatibility: "HDR10".into(),
            ..Default::default()
        };
        let display = OutputEvidence::from_windows(Some((12, 10, 1, 1)));
        for (depth, primaries) in [(8, "BT.2020"), (0, ""), (10, "BT.709")] {
            video.depth = depth;
            video.primaries = primaries.into();
            let route = select_for_output(SourceKind::Local, None, &Engine::ALL, &video, display).unwrap();
            assert_ne!(route.reason, "source-hdr10");
            assert!(!video.presentation(route.engine, display).contains("HDR10 metadata"));
        }
    }

    #[test]
    fn first_audio_header_does_not_guarantee_the_active_track_or_receiver() {
        let mut audio = SourceEvidence {
            status: ProbeStatus::Observed,
            container: "Matroska".into(),
            audios: 1,
            ..Default::default()
        };
        for codec in ["E-AC-3", "MLP FBA", "MLP FBA 16-ch", "TrueHD"] {
            audio.audio_codec = codec.into();
            let route = select_with(SourceKind::Local, None, &Engine::ALL, &audio).unwrap();
            assert_eq!(route.order().collect::<Vec<_>>(), [MpcNative, Vlc]);
            let note = audio.presentation(route.engine, OutputEvidence::default());
            assert!(
                note.contains("first audio stream") && note.contains("Atmos") && note.contains("unverified")
            );
            for (count, subtitles, status) in [
                (2, 0, ProbeStatus::Observed),
                (1, 1, ProbeStatus::Observed),
                (1, 0, ProbeStatus::Limited),
                (1, 0, ProbeStatus::TimedOut),
            ] {
                let other = SourceEvidence { audios: count, subtitles, status, ..audio.clone() };
                assert_eq!(select_with(SourceKind::Local, None, &Engine::ALL, &other).unwrap().engine, Vlc);
            }
        }
        for codec in ["PCM", "ALAC", "AC-3", "A_TRUEHD_other", "Atmos", ""] {
            audio.audio_codec = codec.into();
            assert_eq!(select_with(SourceKind::Local, None, &Engine::ALL, &audio).unwrap().engine, Vlc);
        }
    }

    #[test]
    fn bounded_bdav_and_av1_headers_drive_qualified_hdr_without_inventing_dv() {
        let hdr = OutputEvidence::from_windows(Some((12, 10, 1, 1)));
        let sdr = OutputEvidence::from_windows(Some((0, 8, 1, 0)));
        for (container, videos, codec) in [("BDAV", 2, "HEVC"), ("MPEG-4", 1, "AV1")] {
            let video = SourceEvidence {
                status: ProbeStatus::Limited,
                reads: 16,
                bytes: 1_048_576,
                videos,
                selected_video: Some(0),
                container: container.into(),
                codec: codec.into(),
                width: 3840,
                height: 2160,
                depth: 10,
                pq: true,
                transfer: "PQ".into(),
                primaries: "BT.2020".into(),
                hdr_compatibility: "HDR10".into(),
                ..Default::default()
            };
            let select = |e: &SourceEvidence, output| {
                select_for_output(SourceKind::Local, None, &Engine::ALL, e, output).unwrap()
            };
            assert_eq!(select(&video, hdr).order().collect::<Vec<_>>(), [MpcNative, Vlc]);
            assert_eq!(select(&video, hdr).reason, "source-hdr10");
            assert_eq!(select(&video, sdr).reason, "source-hdr-on-sdr");
            assert!(video.trace().contains("probe_scope=bounded-hdr-header"));
            assert!(!video.presentation(MpcNative, hdr).contains("Dolby Vision"));
            for depth in [8, 10, 12] {
                let mut incomplete = video.clone();
                incomplete.depth = depth;
                assert_eq!(incomplete.qualified_video(), depth >= 10);
                incomplete.height = 0;
                assert_eq!(select(&incomplete, hdr).reason, "ordinary-local");
            }
            let mut conflicting = video.clone();
            conflicting.hlg = true;
            assert!(!conflicting.qualified_video());
            let mut other = video.clone();
            other.videos = 2;
            other.container = "Matroska".into();
            assert!(!other.qualified_video());
            other = video;
            other.encrypted = true;
            assert!(select_for_output(SourceKind::Local, None, &Engine::ALL, &other, hdr).is_none());
        }
    }

    #[test]
    fn every_automatic_candidate_has_a_winning_case_and_replay_is_deterministic() {
        let mut winners = Vec::new();
        for subset in 0..8 {
            let installed: Vec<_> = Engine::ALL
                .into_iter()
                .enumerate()
                .filter_map(|(i, e)| (subset & (1 << i) != 0).then_some(e))
                .collect();
            for source in [
                SourceKind::Local,
                SourceKind::Dvd,
                SourceKind::Address,
                SourceKind::Share,
                SourceKind::SharedDvd,
                SourceKind::UnsupportedDvd,
            ] {
                let Some(route) = select(source, None, &installed) else { continue };
                let replay = select(source, None, &installed).unwrap();
                assert!(route.order().eq(replay.order()));
                assert!(route.order().all(|e| installed.contains(&e) && e != Mpc && source.accepts(e)));
                assert_ne!(route.alternative, Some(route.engine));
                if subset == 7 && !winners.contains(&route.engine) {
                    winners.push(route.engine);
                }
            }
        }
        assert_eq!(winners, [Vlc, MpcNative]);
    }
    #[test]
    fn monitor_mode_changes_the_hdr_route_without_changing_manual_or_ordinary_playback() {
        let mut video = SourceEvidence {
            status: ProbeStatus::Observed,
            selected_video: Some(0),
            codec: "HEVC".into(),
            depth: 10,
            pq: true,
            hdr_compatibility: "HDR10".into(),
            ..Default::default()
        };
        let select = |e: &SourceEvidence, output| {
            select_for_output(SourceKind::Local, None, &Engine::ALL, e, output).unwrap()
        };
        let hdr = OutputEvidence::from_windows(Some((12, 10, 1, 1)));
        let sdr = OutputEvidence::from_windows(Some((0, 8, 1, 0)));
        assert_eq!(select(&video, hdr).engine, MpcNative);
        assert!(video.presentation(MpcNative, hdr).contains("HDR10 metadata"));
        assert_eq!((select(&video, sdr).engine, select(&video, sdr).reason), (Vlc, "source-hdr-on-sdr"));
        assert!(video.presentation(Vlc, sdr).contains("HDR-to-SDR conversion"));
        for report in [
            None,
            Some((-1, -1, -1, -1)),
            Some((12, 8, 1, 1)),
            Some((12, 127, 1, 1)),
            Some((0, 10, 1, 1)),
            Some((12, 10, 1, 0)),
            Some((12, 10, 0, 1)),
        ] {
            let unknown = OutputEvidence::from_windows(report);
            assert!(unknown.trace().ends_with("unconfirmed"));
            assert!(video.presentation(MpcNative, unknown).contains("has not been confirmed"));
        }
        let pinned =
            select_for_output(SourceKind::Local, Some(MpcNative), &Engine::ALL, &video, sdr).unwrap();
        assert_eq!((pinned.reason, pinned.alternative), ("explicit", None));
        let only_native = select_for_output(SourceKind::Local, None, &[MpcNative], &video, sdr).unwrap();
        assert_eq!(
            (only_native.engine, only_native.alternative, only_native.reason),
            (MpcNative, None, "available-package-engine")
        );
        video.pq = false;
        video.hdr_compatibility.clear();
        video.hlg = true;
        assert_eq!(select(&video, sdr).engine, Vlc);
        assert_eq!(select(&video, hdr).reason, "source-hlg");
        video.hlg = false;
        for output in [hdr, sdr, OutputEvidence::default()] {
            for bits in [8, 10, 12] {
                video.depth = bits;
                assert_eq!(select(&video, output).reason, "ordinary-local");
                assert_eq!(
                    video.presentation(Vlc, output).contains("source is 8-bit"),
                    bits == 8 && output == hdr
                );
                assert_eq!(video.presentation(Vlc, output).contains("more than 10 bits"), bits > 10);
            }
        }
    }

    #[test]
    fn dolby_compatibility_and_source_encryption_are_separate_from_display_support() {
        let sdr = OutputEvidence::from_windows(Some((0, 8, 0, 0)));
        let mut video = SourceEvidence {
            status: ProbeStatus::Observed,
            selected_video: Some(0),
            codec: "HEVC".into(),
            depth: 10,
            pq: true,
            dolby_vision: true,
            hdr_profile: "dvhe.05".into(),
            ..Default::default()
        };
        let select = |e: &SourceEvidence| select_for_output(SourceKind::Local, None, &Engine::ALL, e, sdr);
        assert_eq!(select(&video).unwrap().engine, MpcNative);
        let dv_only = video.presentation(MpcNative, sdr);
        assert!(
            dv_only.contains("No compatible HDR10") && dv_only.contains("no native Dolby Vision signalling")
        );
        assert!(!dv_only.contains("HDR-to-SDR"));
        for (compatibility, note) in
            [("HDR10 / HDR10", "HDR10-compatible base"), ("HLG", "HLG base"), ("SDR", "SDR-compatible base")]
        {
            video.hdr_profile = "dvhe.08".into();
            video.hdr_compatibility = compatibility.into();
            assert_eq!(select(&video).unwrap().engine, Vlc);
            assert!(video.presentation(Vlc, sdr).contains(note));
        }
        video.encrypted = true;
        assert!(select(&video).is_none());
        assert!(video.automatic_block_reason().unwrap().contains("no authorized protected-media provider"));
        let pinned = select_for_output(SourceKind::Local, Some(Vlc), &Engine::ALL, &video, sdr).unwrap();
        assert_eq!((pinned.engine, pinned.alternative), (Vlc, None));
        video.status = ProbeStatus::Limited;
        assert!(video.automatic_block_reason().is_none());
        assert_eq!(select(&video).unwrap().reason, "ordinary-local");
    }
    #[test]
    fn hdr_priority_requires_a_qualified_default_stream_and_preserves_overrides() {
        let mut hdr = SourceEvidence {
            status: ProbeStatus::Observed,
            selected_video: Some(1),
            codec: "HEVC".into(),
            depth: 10,
            pq: true,
            hdr_compatibility: "HDR10".into(),
            ..Default::default()
        };
        let first = |e: &SourceEvidence| select_with(SourceKind::Local, None, &Engine::ALL, e).unwrap();
        assert_eq!(
            (first(&hdr).engine, first(&hdr).alternative, first(&hdr).reason),
            (MpcNative, Some(Vlc), "source-hdr10")
        );
        let pinned = select_with(SourceKind::Local, Some(Vlc), &Engine::ALL, &hdr).unwrap();
        assert_eq!((pinned.engine, pinned.alternative, pinned.reason), (Vlc, None, "explicit"));
        assert_eq!(select_with(SourceKind::Address, None, &Engine::ALL, &hdr).unwrap().engine, Vlc);
        assert!(select_with(SourceKind::Local, None, &[Mpc], &hdr).is_none());
        hdr.dolby_vision = true;
        assert_eq!(first(&hdr).reason, "source-dolby-vision");
        hdr.hdr_compatibility.clear();
        hdr.hdr_profile = "dvhe.05".into();
        assert_eq!(first(&hdr).reason, "source-dolby-vision-no-declared-fallback");
        assert!(hdr.trace().contains("hdr10_base=not-signalled output_fidelity=unverified"));
        hdr.dolby_vision = false;
        assert_eq!(first(&hdr).reason, "source-pq");
        hdr.hlg = true;
        assert_eq!(first(&hdr).engine, Vlc); // contradictory transfer tags
        hdr.pq = false;
        assert_eq!(first(&hdr).reason, "source-hlg");
        for status in
            [ProbeStatus::TimedOut, ProbeStatus::Limited, ProbeStatus::Unavailable, ProbeStatus::NotProbed]
        {
            hdr.status = status;
            assert_eq!(first(&hdr).engine, Vlc);
        }
        hdr.status = ProbeStatus::Observed;
        hdr.selected_video = None;
        assert_eq!(first(&hdr).engine, Vlc);
        hdr.selected_video = Some(0);
        hdr.hlg = false;
        for depth in [8, 10, 12] {
            hdr.depth = depth;
            assert_eq!(first(&hdr).engine, Vlc); // depth alone does not establish HDR
        }
    }
    #[test]
    fn package_source_and_override_choose_real_engines() {
        let full = Engine::ALL;
        let local = select(SourceKind::Local, None, &full).unwrap();
        assert_eq!((local.engine, local.alternative), (Vlc, Some(MpcNative)));
        let dvd = select(SourceKind::Dvd, None, &full).unwrap();
        assert_eq!((dvd.engine, dvd.alternative), (MpcNative, Some(Vlc)));
        let portable = select(SourceKind::Local, None, &[MpcNative]).unwrap();
        assert_eq!((portable.engine, portable.alternative), (MpcNative, None));
        for (source, engine) in
            [(SourceKind::Address, MpcNative), (SourceKind::Dvd, Mpc), (SourceKind::Share, MpcNative)]
        {
            assert!(select(source, Some(engine), &full).is_none());
        }
        assert!(select(SourceKind::Address, None, &[MpcNative]).is_none());
        assert!(select(SourceKind::Local, None, &[Mpc]).is_none());
        assert!(select(SourceKind::Local, Some(Vlc), &[MpcNative]).is_none());
        for engine in full {
            let explicit = select(SourceKind::Local, Some(engine), &full).unwrap();
            assert_eq!((explicit.engine, explicit.alternative), (engine, None));
        }
    }
    #[test]
    fn source_classification_preserves_windows_paths() {
        for (s, k) in [
            (r"C:\Films\A.mkv", SourceKind::Local),
            (r"C://Films/A.mp4", SourceKind::Local),
            (r"\\?\C:\Movies\A.mkv", SourceKind::Local),
            (r"\\server\movies\a.mp4", SourceKind::Share),
            ("//server/movies/a.mp4", SourceKind::Share),
            (r"\\?\UNC\server\m\a", SourceKind::Share),
            ("https://media.example/movie.mkv?hdr=true", SourceKind::Address),
            ("udp://@239.1.1.1:1234", SourceKind::Address),
        ] {
            assert_eq!(SourceKind::of(Path::new(s), false), k, "{s}");
        }
        assert_eq!(SourceKind::of(Path::new("authored disc"), true), SourceKind::Dvd);
        for p in [r"\\media-host\films\Disc A", r"\\?\UNC\media-host\films\Disc A", "//127.0.0.1/films/disc"]
        {
            let kind = SourceKind::of(Path::new(p), true);
            assert_eq!(kind, SourceKind::SharedDvd);
            let route = select(kind, None, &Engine::ALL).unwrap();
            assert_eq!((route.engine, route.alternative), (Vlc, None));
            assert!(select(kind, Some(Mpc), &Engine::ALL).is_none());
            assert!(select(kind, None, &[MpcNative]).is_none());
        }
        for p in [r"\\LOCALHOST\films\Disc A", r"\\.\device", r"\\?\Volume{abc}\disc"] {
            let kind = SourceKind::of(Path::new(p), true);
            assert_eq!(kind, SourceKind::UnsupportedDvd);
            assert!(select(kind, None, &Engine::ALL).is_none());
            assert!(select(kind, Some(Vlc), &Engine::ALL).is_none());
        }
    }
}

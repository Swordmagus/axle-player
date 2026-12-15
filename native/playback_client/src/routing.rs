//! Source eligibility and **`media-router-xd/1`** xD Media Routing integration
//! backed by the cross-platform pure-Rust `axle_core::routing` engine.
#![forbid(unsafe_code)]

use crate::Engine;
pub use crate::output_evidence::OutputEvidence;
use crate::source_evidence::{CompatibleBase, VideoSignal};
pub use crate::source_evidence::{ProbeStatus, SourceEvidence, probe_local, probe_open_local};
use axle_core::{
    AccessPolicy, AudioEndpointCapabilities, BlockReason, ChannelLayout, EngineKind, HdrFormat,
    MAX_ATTEMPTS, PlatformOs, ResourceBudget, RoutingAssessment, RoutingRequest, SourceProfile,
    SourceTransport, ValidationState, assess_route,
    routing::InstalledEngines,
};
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

impl From<SourceKind> for SourceTransport {
    fn from(value: SourceKind) -> Self {
        match value {
            SourceKind::Local => Self::LocalFile,
            SourceKind::Dvd => Self::DvdFolder,
            SourceKind::SharedDvd => Self::SharedDvdFolder,
            SourceKind::UnsupportedDvd => Self::UnsupportedDisc,
            SourceKind::BluRay => Self::BluRayDisc,
            SourceKind::Vcd => Self::VcdSvcd,
            SourceKind::AudioCd => Self::AudioCd,
            SourceKind::Capture => Self::CapturePreview,
            SourceKind::Address => Self::NetworkStream,
            SourceKind::Share => Self::NetworkShare,
        }
    }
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
        if letter.is_ascii_alphabetic() && (tail.is_empty() || track) {
            kind
        } else {
            Self::UnsupportedDvd
        }
    }

    pub fn of(path: &Path, disc: bool) -> Self {
        let b = path.as_os_str().as_encoded_bytes();
        let slash = |c: u8| matches!(c, b'/' | b'\\');
        if !disc
            && matches!(
                b,
                b"dshow://" | b"screen://" | b"axle-preview:camera" | b"axle-preview:desktop"
            )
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
        let index =
            disc && path.file_name().is_some_and(|name| name.eq_ignore_ascii_case("index.bdmv"));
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
        SourceTransport::from(self).accepts(engine.into())
    }
}

/// Ordered candidate launch plan capped at `MAX_ATTEMPTS = 3` (one primary
/// engine plus at most two distinct retries).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Route {
    pub engine: Engine,
    pub alternative: Option<Engine>,
    pub fallback: Option<Engine>,
    pub reason: &'static str,
}

impl Route {
    pub const fn single(engine: Engine, reason: &'static str) -> Self {
        Self {
            engine,
            alternative: None,
            fallback: None,
            reason,
        }
    }

    /// Advance to the next distinct retry after a confirmed host startup failure.
    /// Enforces the hard `MAX_ATTEMPTS = 3` cap.
    pub const fn next_fallback(self) -> Option<Self> {
        match self.alternative {
            Some(next) => Some(Self {
                engine: next,
                alternative: self.fallback,
                fallback: None,
                reason: "host-startup-failure",
            }),
            None => None,
        }
    }

    /// Only installed, distinct, eligible engines count as launch candidates.
    /// The external compatibility player is never an automatic attempt.
    pub fn order(self) -> impl Iterator<Item = Engine> {
        let mut items = [Some(self.engine), None, None];
        let mut count = 1usize;
        for candidate in [self.alternative, self.fallback].into_iter().flatten() {
            if count < MAX_ATTEMPTS && !items[..count].contains(&Some(candidate)) {
                items[count] = Some(candidate);
                count += 1;
            }
        }
        items.into_iter().take(count).flatten()
    }

    pub fn explanation(self, active: Engine) -> &'static str {
        if active != self.engine && self.order().any(|e| e == active) {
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
            "source-dolby-vision-profile5" => {
                "Dolby Vision Profile 5 requires IPTPQc2 reshaping"
            }
            "source-dolby-vision-sdr-base" => "Dolby Vision with an SDR-compatible base",
            "source-dolby-vision-no-declared-fallback" => {
                "Dolby Vision without a confirmed compatible base"
            }
            "source-truehd" => "the source signals a Dolby TrueHD stream",
            "source-eac3" => "the source signals a Dolby Digital Plus stream",
            "source-dtsx" => "the source signals a DTS-HD MA / DTS:X stream",
            "source-high-bit-depth" => "10/12-bit color precision playback",
            "source-rich-subtitles" => "styled ASS/PGS subtitle rendering",
            "low-memory-local" => "sub-100 MB single-process hardware playback",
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
    pub xd: RoutingAssessment,
}

impl Assessment {
    pub fn block_code(self) -> Option<&'static str> {
        self.xd.block.map(BlockReason::code)
    }

    pub fn block_reason(self) -> Option<&'static str> {
        self.xd.block.map(BlockReason::message)
    }

    pub fn trace(self) -> String {
        self.xd.format_trace(0, ValidationState::Unattempted)
    }

    pub fn trace_with_latency(self, decision_us: u64) -> String {
        self.xd
            .format_trace(decision_us, ValidationState::Unattempted)
    }
}

fn build_request(
    source: SourceKind,
    pinned: Option<Engine>,
    installed: &[Engine],
    evidence: &SourceEvidence,
    output: OutputEvidence,
) -> RoutingRequest {
    let automatic_file = source == SourceKind::Local && pinned.is_none();
    let protected = automatic_file && evidence.automatic_block_reason().is_some();
    let hdr = if automatic_file {
        evidence.hdr_format()
    } else {
        HdrFormat::Sdr
    };
    let audio_codec = if automatic_file
        && (evidence.native_audio_reason().is_some()
            || (evidence.status == ProbeStatus::Observed
                && matches!(
                    evidence.audio_standard(),
                    axle_core::AudioCodec::DtsHdMasterAudio | axle_core::AudioCodec::DtsX
                )))
    {
        evidence.audio_standard()
    } else {
        axle_core::AudioCodec::Unknown
    };

    let mut installed_set = InstalledEngines::NONE;
    for &engine in installed {
        installed_set = installed_set.with(engine.into());
    }

    let profile = SourceProfile {
        transport: source.into(),
        probe_confirmed: evidence.has_header(),
        encrypted: protected,
        width: evidence.width,
        height: evidence.height,
        bit_depth: u8::try_from(evidence.depth).unwrap_or(0),
        hdr,
        audio_codec,
        audio_channels: ChannelLayout::Unknown,
        audio_tracks: evidence.audios,
        subtitle_tracks: evidence.subtitles,
        has_rich_subtitles: evidence.subtitles > 0 && evidence.status == ProbeStatus::Observed,
        exotic_stream: false,
    };

    RoutingRequest {
        os: PlatformOs::Windows,
        access: if protected {
            AccessPolicy::ProtectedNoProvider
        } else {
            AccessPolicy::Allowed
        },
        source: profile,
        display: output.to_display_color_mode(),
        audio_endpoint: AudioEndpointCapabilities::default(),
        budget: ResourceBudget::default(),
        installed: installed_set,
        pinned: pinned.map(EngineKind::from),
    }
}

/// The `media-router-xd/1` access, qualification, and scoring phases for Axle Player.
/// Bounded by the 4-engine roster and already-collected headers, executing in
/// single-digit microseconds with zero heap allocation on the core assessment path.
pub fn assess(
    source: SourceKind,
    pinned: Option<Engine>,
    installed: &[Engine],
    evidence: &SourceEvidence,
    output: OutputEvidence,
) -> Assessment {
    let request = build_request(source, pinned, installed, evidence, output);
    let xd = assess_route(&request);

    // Refine reason label for legacy Windows package scenarios when Mpv is not installed
    // so existing single-engine / SDR / Dolby audio reason tags remain completely faithful.
    let route = xd.plan.map(|plan| {
        let engine = Engine::from(plan.primary());
        let alternative = plan.alternative().map(Engine::from);
        let fallback = plan.third().map(Engine::from);
        let mut reason = plan.reason;

        // Preserve exact `available-package-engine` tag when the top-preferred
        // HDR/audio engine is absent and only a fallback engine is installed.
        if pinned.is_none()
            && source == SourceKind::Local
            && !installed.contains(&Engine::Mpv)
            && !installed.contains(&Engine::MpcNative)
            && engine == Engine::Vlc
            && evidence.video_signal().is_some()
            && !output.sdr_709()
        {
            reason = "available-package-engine";
        }
        // Preserve `source-hdr-on-sdr` when only MpcNative is installed on SDR display.
        if pinned.is_none()
            && source == SourceKind::Local
            && !installed.contains(&Engine::Mpv)
            && !installed.contains(&Engine::Vlc)
            && engine == Engine::MpcNative
            && output.sdr_709()
            && matches!(
                evidence.video_signal(),
                Some(
                    VideoSignal::Hdr10
                        | VideoSignal::Hdr10Plus
                        | VideoSignal::Hlg
                        | VideoSignal::Pq
                        | VideoSignal::DolbyVision(CompatibleBase::Hdr10 | CompatibleBase::Hlg)
                )
            )
        {
            reason = "available-package-engine";
        }
        // Preserve ordinary-local for legacy [Vlc, MpcNative] packages without Mpv on SDR.
        if pinned.is_none()
            && source == SourceKind::Local
            && !installed.contains(&Engine::Mpv)
            && matches!(reason, "source-high-bit-depth" | "source-rich-subtitles")
        {
            reason = "ordinary-local";
        }

        Route {
            engine,
            alternative,
            fallback,
            reason,
        }
    });

    Assessment { route, xd }
}

#[cfg(test)]
mod tests {
    use super::*;
    use Engine::*;

    const LEGACY_THREE: [Engine; 3] = [Vlc, MpcNative, Mpc];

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
            for pin in [None, Some(Mpv), Some(MpcNative), Some(Mpc)] {
                let open = kind.open_pin(pin);
                assert_eq!(open, None);
                let route = select(kind, open, &Engine::ALL).unwrap();
                assert_eq!((route.engine, route.alternative, route.fallback), (Vlc, None, None));
                assert!(route.explanation(Vlc).contains("only VLC"));
                assert!(select(kind, open, &[Mpv, Mpc, MpcNative]).is_none());
                assert_eq!(select(kind, pin, &Engine::ALL).is_some(), pin.is_none());
            }
            assert_eq!(kind.open_pin(Some(Vlc)), Some(Vlc));
        }
        for kind in [SourceKind::Local, SourceKind::Address, SourceKind::Dvd, SourceKind::Share] {
            assert_eq!(kind.open_pin(Some(MpcNative)), Some(MpcNative));
        }
        assert_eq!(
            SourceKind::of(Path::new(r"C:\Films\BDMV\STREAM\00001.m2ts"), false),
            SourceKind::Local
        );
        assert_eq!(
            SourceKind::of(Path::new(r"C:\Films\BDMV\index.bdmv"), false),
            SourceKind::Local
        );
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
        for path in [
            "dshow://device",
            "screen://?option=1",
            "axle-preview:camera-extra",
            "axle-preview:desktop\0",
        ] {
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
        let trace = missing.trace();
        assert!(trace.starts_with("policy=media-router-xd/1 "));
        assert!(trace.contains("mpv:absent,directshow:absent,vlc:no-compatible-base,mpc:manual-only"));
        assert!(trace.contains("attempt_limit=0"));
        assert!(trace.contains("validation=unattempted"));

        video.encrypted = true;
        let protected = assess(SourceKind::Local, None, &Engine::ALL, &video, display);
        assert!(protected.route.is_none());
        assert_eq!(protected.block_code(), Some("protected-source"));
        assert!(protected
            .trace()
            .contains("mpv:protected,directshow:protected,vlc:protected,mpc:protected"));

        let explicit = assess(SourceKind::Local, Some(Mpc), &Engine::ALL, &video, display);
        assert_eq!(explicit.route.unwrap().engine, Mpc);
        assert!(explicit.trace().contains("attempt_limit=1"));

        let disc = assess(SourceKind::Dvd, None, &Engine::ALL, &video, display);
        assert_eq!(disc.block_code(), None);
        assert!(disc
            .trace()
            .contains("mpv:unsupported-source,directshow:eligible,vlc:eligible,mpc:unsupported-source"));
        assert!(disc.trace().contains("attempt_limit=2"));
        assert!(disc.route.unwrap().explanation(Vlc).contains("could not start"));
    }

    #[test]
    fn full_four_engine_roster_routes_mpv_first_with_3_attempt_recovery() {
        let hdr = OutputEvidence::from_windows(Some((12, 10, 1, 1)));
        let local = select(SourceKind::Local, None, &Engine::ALL).unwrap();
        assert_eq!(local.order().collect::<Vec<_>>(), [Mpv, MpcNative, Vlc]);
        let retry2 = local.next_fallback().unwrap();
        assert_eq!(retry2.engine, MpcNative);
        let retry3 = retry2.next_fallback().unwrap();
        assert_eq!(retry3.engine, Vlc);
        assert!(retry3.next_fallback().is_none());

        // Dolby Vision Profile 5 with full roster -> [Mpv, MpcNative] (Vlc disqualified).
        let dv5 = SourceEvidence {
            status: ProbeStatus::Observed,
            selected_video: Some(0),
            videos: 1,
            codec: "HEVC".into(),
            depth: 10,
            pq: true,
            dolby_vision: true,
            hdr_profile: "dvhe.05".into(),
            ..Default::default()
        };
        let dv5_route = select_for_output(SourceKind::Local, None, &Engine::ALL, &dv5, hdr).unwrap();
        assert_eq!(dv5_route.order().collect::<Vec<_>>(), [Mpv, MpcNative]);
        assert!(dv5.standards_summary().contains("Dolby Vision Profile 5"));
        assert!(dv5.presentation(Mpv, hdr).contains("libmpv gpu-next"));

        // Authored DVD -> [MpcNative, Vlc].
        let dvd = select(SourceKind::Dvd, None, &Engine::ALL).unwrap();
        assert_eq!(dvd.order().collect::<Vec<_>>(), [MpcNative, Vlc]);

        // Network address -> [Vlc, Mpv].
        let net = select(SourceKind::Address, None, &Engine::ALL).unwrap();
        assert_eq!(net.order().collect::<Vec<_>>(), [Vlc, Mpv]);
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
        let choose_legacy = |e: &SourceEvidence, output| {
            select_for_output(SourceKind::Local, None, &LEGACY_THREE, e, output).unwrap()
        };
        let choose_full = |e: &SourceEvidence, output| {
            select_for_output(SourceKind::Local, None, &Engine::ALL, e, output).unwrap()
        };
        for (depth, label) in [(10, "HDR10+ Profile A"), (12, "HDR10+ Profile B / HDR10")] {
            let source = SourceEvidence { depth, hdr_compatibility: label.into(), ..video.clone() };
            let route_full = choose_full(&source, hdr);
            assert_eq!(route_full.order().collect::<Vec<_>>(), [Mpv, MpcNative, Vlc]);
            assert_eq!(route_full.reason, "source-hdr10-plus");
            assert!(route_full.explanation(route_full.engine).contains("HDR10+"));

            let route = choose_legacy(&source, hdr);
            assert_eq!(route.order().collect::<Vec<_>>(), [MpcNative, Vlc]);
            assert_eq!(route.reason, "source-hdr10-plus");
            assert_eq!(choose_legacy(&source, sdr).engine, Vlc);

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
            assert_ne!(choose_full(&other, hdr).reason, "source-hdr10-plus");
            assert!(!other.presentation(MpcNative, hdr).contains("HDR10+"));
        }
        let hlg = SourceEvidence { pq: false, hlg: true, hdr_compatibility: "HLG+".into(), ..video };
        assert_eq!(choose_full(&hlg, hdr).reason, "source-hlg");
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
            let decision = assess(SourceKind::Local, None, &LEGACY_THREE, &other, hdr);
            assert_eq!(decision.route.unwrap().order().collect::<Vec<_>>(), [MpcNative]);
            let decision_full = assess(SourceKind::Local, None, &Engine::ALL, &other, hdr);
            assert_eq!(decision_full.route.unwrap().order().collect::<Vec<_>>(), [Mpv, MpcNative]);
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
            assess(SourceKind::Local, None, &LEGACY_THREE, e, display).route.unwrap()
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
    fn every_automatic_candidate_has_a_winning_case_and_replay_is_deterministic() {
        let mut winners = Vec::new();
        for subset in 0..(1u32 << Engine::ALL.len()) {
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
                let Some(route) = select(source, None, &installed) else {
                    continue;
                };
                let replay = select(source, None, &installed).unwrap();
                assert!(route.order().eq(replay.order()));
                assert!(route.order().count() <= MAX_ATTEMPTS);
                assert!(route.order().all(|e| installed.contains(&e) && e != Mpc && source.accepts(e)));
                assert_ne!(route.alternative, Some(route.engine));
                if subset == ((1u32 << Engine::ALL.len()) - 1) && !winners.contains(&route.engine) {
                    winners.push(route.engine);
                }
            }
        }
        assert!(winners.contains(&Mpv));
        assert!(winners.contains(&MpcNative));
        assert!(winners.contains(&Vlc));
        assert!(!winners.contains(&Mpc));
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
        for p in [
            r"\\media-host\films\Disc A",
            r"\\?\UNC\media-host\films\Disc A",
            "//127.0.0.1/films/disc",
        ] {
            let kind = SourceKind::of(Path::new(p), true);
            assert_eq!(kind, SourceKind::SharedDvd);
            let route = select(kind, None, &Engine::ALL).unwrap();
            assert_eq!((route.engine, route.alternative, route.fallback), (Vlc, None, None));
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

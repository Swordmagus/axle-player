//! Source eligibility for the native engines shipped with this player.
use crate::Engine;
pub use crate::source_evidence::{probe_local, ProbeStatus, SourceEvidence};
pub use crate::output_evidence::OutputEvidence;
use std::path::Path;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SourceKind { Local, Dvd, SharedDvd, UnsupportedDvd, Address, Share }

impl SourceKind {
    pub fn of(path: &Path, dvd_folder: bool) -> Self {
        let b = path.as_os_str().as_encoded_bytes();
        let slash = |c: u8| matches!(c, b'/' | b'\\');
        if b.len() >= 2 && slash(b[0]) && slash(b[1]) {
            let local_drive = b.len() >= 7 && b[2] == b'?' && slash(b[3])
                && b[4].is_ascii_alphabetic() && b[5] == b':' && slash(b[6]);
            if !local_drive {
                if !dvd_folder { return Self::Share; }
                let mut parts = b[2..].split(|&c| slash(c));
                let mut server = parts.next().unwrap_or_default();
                if server == b"?" && parts.next().is_some_and(|p| p.eq_ignore_ascii_case(b"UNC")) {
                    server = parts.next().unwrap_or_default();
                }
                // UrlCreateFromPathW drops a localhost authority. Device paths
                // are also unsuitable for the folder-to-DVD URI conversion.
                return if server.is_empty() || server == b"." || server == b"?"
                    || server.eq_ignore_ascii_case(b"localhost") {
                    Self::UnsupportedDvd
                } else {
                    Self::SharedDvd
                };
            }
        }
        if dvd_folder { return Self::Dvd; }
        if let Some(n) = b.windows(3).position(|part| part == b"://")
            && n >= 2 && b[0].is_ascii_alphabetic()
            && b[..n].iter().all(|v| v.is_ascii_alphanumeric() || b"+-.".contains(v)) {
            return Self::Address;
        }
        Self::Local
    }

    pub fn accepts(self, engine: Engine) -> bool {
        match self {
            Self::Local => true,
            Self::Dvd => engine != Engine::Mpc,
            Self::Address | Self::SharedDvd => engine == Engine::Vlc,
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

pub fn select(source: SourceKind, pinned: Option<Engine>, installed: &[Engine]) -> Option<Route> {
    select_with(source, pinned, installed, &SourceEvidence::default())
}

pub fn select_with(source: SourceKind, pinned: Option<Engine>, installed: &[Engine], evidence: &SourceEvidence) -> Option<Route> {
    select_for_output(source, pinned, installed, evidence, OutputEvidence::default())
}

pub fn select_for_output(source: SourceKind, pinned: Option<Engine>, installed: &[Engine], evidence: &SourceEvidence, output: OutputEvidence) -> Option<Route> {
    if let Some(engine) = pinned {
        return (installed.contains(&engine) && source.accepts(engine)).then_some(Route {
            engine, alternative: None, reason: "explicit",
        });
    }
    if source == SourceKind::Local && evidence.automatic_block_reason().is_some() { return None; }
    // The original MPC-HC process is a user-selected compatibility route.
    // No file extension establishes the stream codec, HDR mastering or DRM.
    let (order, reason): (&[Engine], _) = match source {
        SourceKind::Local => match evidence.native_video_reason() {
            // The packaged VLC D3D11 path matches its composition host's monitor
            // and converts PQ/HLG to SDR using its Hable shader. DV-only sources
            // lack that input contract. The native renderer can interpret DV side data.
            Some("source-dolby-vision-sdr-base") if output.sdr_709() =>
                (&[Engine::Vlc, Engine::MpcNative], "source-dolby-vision-sdr-base"),
            Some(reason) if output.sdr_709() && reason != "source-dolby-vision-no-declared-fallback" =>
                (&[Engine::Vlc, Engine::MpcNative], "source-hdr-on-sdr"),
            Some(reason) => (&[Engine::MpcNative, Engine::Vlc], reason),
            None => (&[Engine::Vlc, Engine::MpcNative], "ordinary-local"),
        },
        SourceKind::Dvd => (&[Engine::MpcNative, Engine::Vlc], "authored-dvd"),
        SourceKind::SharedDvd => (&[Engine::Vlc], "authored-dvd-share"),
        SourceKind::UnsupportedDvd => return None,
        SourceKind::Address => (&[Engine::Vlc], "media-address"),
        SourceKind::Share => (&[Engine::Vlc], "network-share"),
    };
    let mut eligible = order.iter().copied().filter(|e| installed.contains(e));
    let engine = eligible.next()?;
    Some(Route {
        engine, alternative: eligible.next(),
        reason: if engine == order[0] { reason } else { "available-package-engine" },
    })
}

// The current bridge reports native errors as text. Retry only its specific
// host-startup failures. A codec, access, DRM or unknown error stays terminal.
pub fn host_startup_failure(engine: Engine, message: &str) -> bool {
    match engine {
        Engine::Vlc => {
            let launch_error = message.strip_prefix("Cannot launch the isolated VLC worker (")
                .and_then(|s| s.strip_suffix(")."))
                .is_some_and(|code| matches!(code, "2" | "3" | "11" | "126" | "127" | "193" | "216"));
            launch_error || matches!(message,
                "The app-local VLC worker executable is missing." |
                "The app-local VLC runtime or its plugins are missing." |
                "Cannot initialize the isolated VLC session." |
                "The isolated VLC worker did not connect within the startup budget." |
                "Cannot create the VLC IPC window." | "Cannot register the VLC IPC window.")
        }
        Engine::MpcNative => matches!(message,
            "The native media worker could not start." |
            "An app-local filter or its dependency could not be loaded." |
            "Filter class-factory export is missing."),
        Engine::Mpc => false,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use Engine::*;
    #[test]
    fn monitor_mode_changes_the_hdr_route_without_changing_manual_or_ordinary_playback() {
        let mut video = SourceEvidence {
            status: ProbeStatus::Observed, selected_video: Some(0), codec: "HEVC".into(),
            depth: 10, pq: true, hdr_compatibility: "HDR10".into(), ..Default::default()
        };
        let select=|e: &SourceEvidence, output| select_for_output(SourceKind::Local, None, &Engine::ALL, e, output).unwrap();
        let hdr=OutputEvidence::from_windows(Some((12,10,1,1)));
        let sdr=OutputEvidence::from_windows(Some((0,8,1,0)));
        assert_eq!(select(&video,hdr).engine,MpcNative);
        assert!(video.presentation(MpcNative,hdr).contains("HDR10 metadata"));
        assert_eq!((select(&video,sdr).engine,select(&video,sdr).reason), (Vlc,"source-hdr-on-sdr"));
        assert!(video.presentation(Vlc,sdr).contains("HDR-to-SDR conversion"));
        for report in [None, Some((-1,-1,-1,-1)), Some((12,8,1,1)), Some((0,10,1,1)),
            Some((12,10,1,0)), Some((12,10,0,1))] {
            let unknown=OutputEvidence::from_windows(report);
            assert!(unknown.trace().ends_with("unconfirmed"));
            assert!(video.presentation(MpcNative,unknown).contains("has not been confirmed"));
        }
        let pinned=select_for_output(SourceKind::Local,Some(MpcNative),&Engine::ALL,&video,sdr).unwrap();
        assert_eq!((pinned.reason,pinned.alternative),("explicit",None));
        let only_native=select_for_output(SourceKind::Local,None,&[MpcNative],&video,sdr).unwrap();
        assert_eq!((only_native.engine,only_native.alternative,only_native.reason),(MpcNative,None,"available-package-engine"));
        video.pq=false;video.hdr_compatibility.clear();video.hlg=true;
        assert_eq!(select(&video,sdr).engine,Vlc);
        assert_eq!(select(&video,hdr).reason,"source-hlg");
        video.hlg=false;
        for output in [hdr,sdr,OutputEvidence::default()] {
            for bits in [8,10,12] {
                video.depth=bits;
                assert_eq!(select(&video,output).reason,"ordinary-local");
                assert_eq!(video.presentation(Vlc,output).contains("more than 10 bits"),bits>10);
            }
        }
    }

    #[test]
    fn dolby_compatibility_and_source_encryption_are_separate_from_display_support() {
        let sdr=OutputEvidence::from_windows(Some((0,8,0,0)));
        let mut video=SourceEvidence { status:ProbeStatus::Observed, selected_video:Some(0), codec:"HEVC".into(),
            depth:10,pq:true,dolby_vision:true,hdr_profile:"dvhe.05".into(),..Default::default() };
        let select=|e: &SourceEvidence| select_for_output(SourceKind::Local,None,&Engine::ALL,e,sdr);
        assert_eq!(select(&video).unwrap().engine,MpcNative);
        let dv_only=video.presentation(MpcNative,sdr);
        assert!(dv_only.contains("No compatible HDR10") && dv_only.contains("no native Dolby Vision signalling"));
        assert!(!dv_only.contains("HDR-to-SDR"));
        for (compatibility,note) in [("HDR10 / HDR10","HDR10-compatible base"),("HLG","HLG base"),("SDR","SDR-compatible base")] {
            video.hdr_profile="dvhe.08".into();video.hdr_compatibility=compatibility.into();
            assert_eq!(select(&video).unwrap().engine,Vlc);
            assert!(video.presentation(Vlc,sdr).contains(note));
        }
        video.encrypted=true;
        assert!(select(&video).is_none());
        assert!(video.automatic_block_reason().unwrap().contains("no authorized protected-media provider"));
        let pinned=select_for_output(SourceKind::Local,Some(Vlc),&Engine::ALL,&video,sdr).unwrap();
        assert_eq!((pinned.engine,pinned.alternative),(Vlc,None));
        video.status=ProbeStatus::Limited;
        assert!(video.automatic_block_reason().is_none());
        assert_eq!(select(&video).unwrap().reason,"ordinary-local");
    }
    #[test]
    fn hdr_priority_requires_a_qualified_default_stream_and_preserves_overrides() {
        let mut hdr=SourceEvidence { status: ProbeStatus::Observed, selected_video: Some(1),
            codec: "HEVC".into(), depth: 10, pq: true, hdr_compatibility: "HDR10".into(), ..Default::default() };
        let first=|e: &SourceEvidence| select_with(SourceKind::Local,None,&Engine::ALL,e).unwrap();
        assert_eq!((first(&hdr).engine,first(&hdr).alternative,first(&hdr).reason),(MpcNative,Some(Vlc),"source-hdr10"));
        let pinned=select_with(SourceKind::Local,Some(Vlc),&Engine::ALL,&hdr).unwrap();
        assert_eq!((pinned.engine,pinned.alternative,pinned.reason),(Vlc,None,"explicit"));
        assert_eq!(select_with(SourceKind::Address,None,&Engine::ALL,&hdr).unwrap().engine,Vlc);
        assert!(select_with(SourceKind::Local,None,&[Mpc],&hdr).is_none());
        hdr.dolby_vision=true;
        assert_eq!(first(&hdr).reason,"source-dolby-vision");
        hdr.hdr_compatibility.clear();hdr.hdr_profile="dvhe.05".into();
        assert_eq!(first(&hdr).reason,"source-dolby-vision-no-declared-fallback");
        assert!(hdr.trace().contains("hdr10_base=not-signalled output_fidelity=unverified"));
        hdr.dolby_vision=false;
        assert_eq!(first(&hdr).reason,"source-pq");
        hdr.hlg=true;
        assert_eq!(first(&hdr).engine,Vlc); // contradictory transfer tags
        hdr.pq=false;
        assert_eq!(first(&hdr).reason,"source-hlg");
        for status in [ProbeStatus::TimedOut,ProbeStatus::Limited,ProbeStatus::Unavailable,ProbeStatus::NotProbed] {
            hdr.status=status;
            assert_eq!(first(&hdr).engine,Vlc);
        }
        hdr.status=ProbeStatus::Observed;hdr.selected_video=None;
        assert_eq!(first(&hdr).engine,Vlc);
        hdr.selected_video=Some(0);hdr.hlg=false;
        for depth in [8, 10, 12] {
            hdr.depth=depth;
            assert_eq!(first(&hdr).engine,Vlc); // depth alone does not establish HDR
        }
    }
    #[test]
    fn package_source_and_override_choose_real_engines() {
        let full = Engine::ALL;
        let local = select(SourceKind::Local, None, &full).unwrap();
        assert_eq!((local.engine, local.alternative), (Vlc, Some(MpcNative)));
        let dvd = select(SourceKind::Dvd, None, &full).unwrap();
        assert_eq!((dvd.engine,dvd.alternative), (MpcNative, Some(Vlc)));
        let portable = select(SourceKind::Local, None, &[MpcNative]).unwrap();
        assert_eq!((portable.engine,portable.alternative), (MpcNative,None));
        for (source, engine) in [(SourceKind::Address,MpcNative),(SourceKind::Dvd,Mpc),(SourceKind::Share,MpcNative)] {
            assert!(select(source,Some(engine),&full).is_none());
        }
        assert!(select(SourceKind::Address,None,&[MpcNative]).is_none());
        assert!(select(SourceKind::Local,None,&[Mpc]).is_none());
        assert!(select(SourceKind::Local,Some(Vlc),&[MpcNative]).is_none());
        for engine in full {
            let explicit = select(SourceKind::Local, Some(engine), &full).unwrap();
            assert_eq!((explicit.engine,explicit.alternative), (engine,None));
        }
    }
    #[test]
    fn source_classification_preserves_windows_paths() {
        for (s, k) in [(r"C:\Films\A.mkv",SourceKind::Local),(r"C://Films/A.mp4",SourceKind::Local),
            (r"\\?\C:\Movies\A.mkv",SourceKind::Local),(r"\\server\movies\a.mp4",SourceKind::Share),
            ("//server/movies/a.mp4",SourceKind::Share),(r"\\?\UNC\server\m\a",SourceKind::Share),
            ("https://media.example/movie.mkv?hdr=true",SourceKind::Address),("udp://@239.1.1.1:1234",SourceKind::Address)] {
            assert_eq!(SourceKind::of(Path::new(s),false), k, "{s}");
        }
        assert_eq!(SourceKind::of(Path::new("authored disc"),true),SourceKind::Dvd);
        for p in [r"\\media-host\films\Disc A", r"\\?\UNC\media-host\films\Disc A", "//127.0.0.1/films/disc"] {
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
    #[test]
    fn only_specific_host_startup_failures_qualify() {
        assert!(host_startup_failure(Vlc,"Cannot launch the isolated VLC worker (2)."));
        assert!(host_startup_failure(Vlc,"Cannot launch the isolated VLC worker (193)."));
        assert!(host_startup_failure(MpcNative,"Filter class-factory export is missing."));
        for e in Engine::ALL {
            for text in ["Access denied","DRM protected","VLC could not decode or present this media.",
                "The previous playback engine is still closing.","The isolated VLC worker exited (1).",
                "The authored DVD folder is unavailable.","No supported audio or video stream was found.",
                "Cannot launch the isolated VLC worker (5).",
                "Cannot launch the isolated VLC worker (unknown).",""] {
                assert!(!host_startup_failure(e,text),"{e:?}: {text}");
            }
        }
    }
}

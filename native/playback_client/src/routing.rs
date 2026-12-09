//! Source eligibility for the native engines shipped with this player.
use crate::Engine;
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
    if let Some(engine) = pinned {
        return (installed.contains(&engine) && source.accepts(engine)).then_some(Route {
            engine, alternative: None, reason: "explicit",
        });
    }
    // The original MPC-HC process is a user-selected compatibility route.
    // No file extension establishes the stream codec, HDR mastering or DRM.
    let (order, reason): (&[Engine], _) = match source {
        SourceKind::Local => (&[Engine::Vlc, Engine::MpcNative], "ordinary-local"),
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

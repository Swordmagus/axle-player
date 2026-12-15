use super::*;
use crate::library::Source;
use std::{
    fmt::Write,
    io::Write as _,
    mem::{align_of, offset_of, size_of},
    path::PathBuf,
    process::{Command, Stdio},
};

// Compare the compiler's view of both sides of the FFI, including private fields.
// No second list of numeric offsets to maintain or native process to start.
#[test]
fn matches_native_headers() {
    let mut cpp = String::from(
        "#include \"ui_gpui/bridge.h\"\n#include \"src/backend.h\"\n\
        static_assert(sizeof(wchar_t) == 2 && sizeof(bool) == 1 && sizeof(void*) == 8);\n\
        static_assert(int(media::Status::playing) == 2 && int(media::Status::paused) == 3 && int(media::Status::ended) == 4);\n",
    );
    // C++ uses lowerCamelCase where Rust uses snake_case.
    fn camel(name: &str) -> String {
        let mut result = String::new();
        let mut upper = false;
        for c in name.chars() {
            if c == '_' {
                upper = true;
                continue;
            }
            result.push(if upper { c.to_ascii_uppercase() } else { c });
            upper = false;
        }
        result
    }
    macro_rules! layout {
        ($ty:ident, $($field:ident),+ $(,)?) => {{
            let ty = stringify!($ty);
            writeln!(cpp,"static_assert(sizeof({ty}) == {} && alignof({ty}) == {});",
                size_of::<$ty>(), align_of::<$ty>()).unwrap();
            $(writeln!(cpp,"static_assert(offsetof({ty}, {}) == {});",
                camel(stringify!($field)), offset_of!($ty,$field)).unwrap();)+
        }};
    }
    layout!(
        PlaybackState,
        generation,
        surface_generation,
        surface,
        position,
        duration,
        rate,
        extent,
        status,
        capabilities,
        volume,
        muted,
        retired,
        error
    );
    layout!(NavigationState, generation, title, interactive);
    layout!(ChromeFrame, opacity, interactive, animating);
    layout!(LoopMarkers, start, end, has_start, active);
    layout!(SubtitlePicture, serial, width, height);
    layout!(EqualizerConfig, enabled, preamp, bands);
    layout!(
        TransportLayout,
        footer_height,
        bottom_inset,
        timeline_inset,
        clock_width,
        title_inset,
        title_size,
        artwork_width,
        play_size,
        side_width,
        center_width,
        visible
    );
    layout!(
        RingPalette,
        colors,
        offsets,
        start_y,
        end_y,
        count,
        background
    );

    macro_rules! ids {
        ($ty:ident, $native:literal, $($case:ident),+ $(,)?) => {{
            writeln!(cpp,"static_assert(sizeof({}) == {});",$native,size_of::<$ty>()).unwrap();
            $({
                let mut name = stringify!($case).to_owned();
                name[..1].make_ascii_lowercase();
                writeln!(cpp,"static_assert(int({}::{name}) == {});",$native,$ty::$case as i32).unwrap();
            })+
        }};
    }
    ids!(
        Action,
        "PlaybackAction",
        Play,
        Pause,
        Stop,
        Seek,
        Back10,
        Forward30,
        Volume,
        Mute,
        Rate,
        AudioTrack,
        SubtitleTrack,
        SubtitleFile,
        Snapshot,
        NextFrame,
        PreviousChapter,
        NextChapter,
        RendererSettings,
        AudioDelay,
        SubtitleDelay,
        RtxSuperResolution
    );
    ids!(
        Source,
        "LibraryList",
        MusicFolders,
        VideoFolders,
        Music,
        Video,
        Queue,
        Playlists
    );
    ids!(
        NavigationKind,
        "media::NavigationKind",
        VideoTrack,
        Title,
        Chapter,
        DiscMenu
    );
    ids!(
        DiscAction,
        "media::DiscAction",
        Activate,
        Up,
        Down,
        Left,
        Right,
        Open,
        Popup
    );

    let native = std::env::var_os("MEDIA_PLAYER_NATIVE_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from(env!("CARGO_MANIFEST_DIR")).join(".."));
    let mut check = Command::new(std::env::var_os("CXX").unwrap_or_else(|| "clang++".into()))
        .args(["-std=c++20", "-fsyntax-only", "-x", "c++", "-I"])
        .arg(native)
        .arg("-")
        .stdin(Stdio::piped())
        .spawn()
        .expect("set CXX to the x64 Windows clang++ executable");
    check
        .stdin
        .take()
        .unwrap()
        .write_all(cpp.as_bytes())
        .unwrap();
    assert!(
        check.wait().unwrap().success(),
        "C++ and Rust bridge contracts differ"
    );
}

#[test]
fn routes_do_not_conflate_the_two_mpc_paths() {
    assert_eq!(Engine::from_cli("mpv").unwrap().id(), "mpv");
    assert_eq!(Engine::from_cli("mpc-native").unwrap().id(), "directshow");
    assert_eq!(Engine::from_cli("mpc").unwrap().id(), "mpc");
    assert_eq!(Engine::from_cli("vlc").unwrap().id(), "vlc");
    assert_eq!(Engine::from_cli("unsupported"), None);
}

#[test]
fn incomplete_and_retired_pictures_are_ineligible() {
    let mut state = PlaybackState {
        surface: 7,
        surface_generation: 11,
        retired: 0,
        status: 3,
        extent: (1920 << 16) | 1080,
        ..Default::default()
    };
    let first = state.video_source().unwrap();
    assert_eq!((first.width, first.height), (1920, 1080));
    state.surface_generation += 1;
    assert_ne!(Some(first), state.video_source());
    state.retired = 1;
    assert!(state.video_source().is_none());
    state.retired = 0;
    state.status = 1;
    assert_eq!(state.video_source().unwrap().generation, state.surface_generation);
    assert!(!state.can_seek());
    for status in [0, 4, 5] {
        state.status = status;
        assert!(state.video_source().is_none());
    }
    state.status = 1;
    for extent in [0, 1920 << 16, 1080] {
        state.extent = extent;
        assert!(state.video_source().is_none());
    }
}

#[test]
fn capabilities_and_readiness_are_independent() {
    let mut state = PlaybackState {
        capabilities: 1 | 8 | 64,
        status: 1,
        duration: 30.,
        ..Default::default()
    };
    assert!(state.supports(Capability::ExternalSubtitles) && state.supports(Capability::Chapters));
    assert!(state.supports(Capability::Equalizer) && !state.supports(Capability::FrameStep));
    assert!(!state.can_seek());
    state.status = 3;
    assert!(state.can_seek());
    state.duration = f64::INFINITY;
    assert!(!state.can_seek());
}

#[test]
fn delay_input_and_engine_support_match_the_native_timing_contract() {
    assert_eq!(DelayTarget::parse_ms(" +37 "), Some(37));
    assert_eq!(DelayTarget::parse_ms("-2147483648"), Some(i32::MIN));
    assert_eq!(DelayTarget::parse_ms("2147483647"), Some(i32::MAX));
    for bad in ["", "-2147483649", "+", "2147483648", "12.5", "7\0ms"] {
        assert_eq!(DelayTarget::parse_ms(bad), None);
    }
    let mut state = PlaybackState {
        status: 3,
        retired: 0,
        capabilities: 16,
        ..Default::default()
    };
    for engine in Engine::ALL {
        assert!(DelayTarget::Subtitle.available(engine, &state));
        assert_eq!(
            DelayTarget::Audio.available(engine, &state),
            engine != Engine::MpcNative
        );
    }
    state.retired = 1;
    assert!(!DelayTarget::Audio.available(Engine::Vlc, &state));
}

#[test]
fn full_client_playback_fits_the_picture_across_overlay_window_shapes() {
    use crate::viewport::{PictureRect, VideoViewport};

    let fit = |width, height| VideoViewport::FULL_CLIENT.fit(width, height, 640, 360);
    assert_eq!(
        fit(1600.0, 900.0),
        Some(PictureRect {
            x: 0.0,
            y: 0.0,
            width: 1600.0,
            height: 900.0
        }),
    );
    assert_eq!(
        fit(1600.0, 1200.0),
        Some(PictureRect {
            x: 0.0,
            y: 150.0,
            width: 1600.0,
            height: 900.0
        }),
    );
    assert_eq!(
        fit(2048.0, 900.0),
        Some(PictureRect {
            x: 224.0,
            y: 0.0,
            width: 1600.0,
            height: 900.0
        }),
    );
    assert_eq!(
        fit(3840.0, 2160.0),
        Some(PictureRect {
            x: 0.0,
            y: 0.0,
            width: 3840.0,
            height: 2160.0
        }),
    );
}

//! Headless checks against the linked bridge DLL. Never open a playback session.
use media_player_client::{
    Engine, Player, RingPalette, TransportLayout,
    library::{self, Source},
};
use std::path::PathBuf;

#[test]
fn imported_bridge_matches_the_candidate_path() {
    use std::ffi::{OsString, c_void};
    use std::os::windows::ffi::OsStringExt;
    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn GetModuleHandleW(name: *const u16) -> *mut c_void;
        fn GetModuleFileNameW(module: *mut c_void, path: *mut u16, capacity: u32) -> u32;
    }
    let name = "MediaPlayer.PlaybackBridge.dll";
    let expected = PathBuf::from(std::env::var_os("MEDIA_PLAYER_BRIDGE_DIR").unwrap()).join(name);
    let wide: Vec<_> = name.encode_utf16().chain([0]).collect();
    let module = unsafe { GetModuleHandleW(wide.as_ptr()) };
    assert!(!module.is_null());
    let mut path = vec![0u16; 32768];
    let n = unsafe { GetModuleFileNameW(module, path.as_mut_ptr(), path.len() as u32) } as usize;
    assert!(n > 0 && n < path.len());
    let found = PathBuf::from(OsString::from_wide(&path[..n]));
    assert_eq!(
        found.canonicalize().unwrap(),
        expected.canonicalize().unwrap()
    );
}

#[test]
fn picture_fits_the_visible_viewport_without_stretching() {
    use media_player_client::viewport::VideoViewport;
    for viewport in [
        VideoViewport::Window {
            title_height: 32.,
            transport_height: 117.,
        },
        VideoViewport::Window {
            title_height: 0.,
            transport_height: 0.,
        },
        VideoViewport::Rect {
            x: 5.,
            y: 109.,
            width: 128.,
            height: 72.,
        },
    ] {
        for (width, height) in [(536., 322.), (1365., 853.), (3840., 2160.)] {
            for (sw, sh) in [
                (1920, 1080),
                (1280, 960),
                (640, 640),
                (480, 1920),
                (3840, 1600),
            ] {
                let view = viewport.bounds(width, height);
                let pic = viewport.fit(width, height, sw, sh).unwrap();
                assert!(pic.x >= view.x - 0.001 && pic.y >= view.y - 0.001);
                assert!(pic.width <= view.width + 0.001 && pic.height <= view.height + 0.001);
                assert!((pic.width / pic.height - sw as f32 / sh as f32).abs() < 0.001);
                assert!(
                    (pic.width - view.width)
                        .abs()
                        .min((pic.height - view.height).abs())
                        < 0.001
                );
                assert!((2. * (pic.x - view.x) + pic.width - view.width).abs() < 0.001);
                assert!((2. * (pic.y - view.y) + pic.height - view.height).abs() < 0.001);
            }
        }
        assert!(viewport.fit(440., 258., 0, 480).is_none());
        assert!(viewport.fit(f32::NAN, 258., 640, 480).is_none());
        assert!(viewport.fit(440., 0., 640, 480).is_none());
    }
}

fn scratch() -> PathBuf {
    let root = PathBuf::from(std::env::var_os("MEDIA_PLAYER_TEST_ROOT").expect(
        "Set MEDIA_PLAYER_TEST_ROOT to a writable test directory outside the source and runtime",
    ));
    // Refuse to reuse a profile or touch any existing fixture.
    let scratch = root.join(format!("player-client-{}", std::process::id()));
    std::fs::create_dir(&scratch).unwrap();
    scratch
}

#[test]
fn seek_text_is_checked_in_full() {
    assert_eq!(Player::parse_time("01:02.250", 90.), Some(62.25));
    assert_eq!(Player::parse_time("90", 90.), Some(90.));
    for text in ["01:60", "-1", "91", "", "5\0abc"] {
        assert_eq!(Player::parse_time(text, 90.), None, "{text:?}");
    }
}

#[test]
fn footer_layout_follows_mode_and_height() {
    let normal = TransportLayout::calculate(true, true, false, false, false, 1280., 720.);
    let full = TransportLayout::calculate(true, true, true, false, false, 1280., 720.);
    let compact = TransportLayout::calculate(true, true, false, true, false, 350., 200.);
    let short = TransportLayout::calculate(true, true, false, false, false, 535., 100.);
    assert!(normal.shows(TransportLayout::TITLE) && normal.shows(TransportLayout::PROGRESS));
    assert_eq!((normal.play_size, normal.footer_height), (50., 117.));
    assert!(!full.shows(TransportLayout::TITLE) && full.shows(TransportLayout::PROGRESS));
    assert_eq!((full.play_size, full.bottom_inset), (50., 32.));
    assert_eq!((compact.play_size, compact.footer_height), (36., 48.));
    assert!(!compact.shows(TransportLayout::PROGRESS));
    assert!(!short.shows(TransportLayout::PROGRESS));
}

#[test]
fn ring_keeps_each_interaction_state() {
    for (state, count, start_y, first) in
        [(0, 7, 0.15, 0.29), (1, 7, 0.135, 0.19), (2, 6, 0.17, 0.40)]
    {
        let ring = RingPalette::reference(state);
        assert_eq!(ring.count, count);
        assert_eq!(ring.start_y, start_y);
        assert_eq!(ring.colors[0], 0xffed7525);
        assert_eq!(ring.offsets[0], first);
        assert!(
            ring.offsets[..count as usize]
                .windows(2)
                .all(|pair| pair[0] < pair[1])
        );
    }
}

#[test]
fn unicode_queue_and_playlist_round_trip_through_private_store() {
    let root = scratch();
    let profile = root.join("profile");
    let media = root.join("video");
    std::fs::create_dir(&profile).unwrap();
    std::fs::create_dir(&media).unwrap();
    let clips = [media.join("Béta 🎵.mp4"), media.join("Second.mp4")];
    for file in &clips {
        std::fs::write(file, b"").unwrap();
    }
    assert!(library::set_folder(&profile, false, true, &media));
    assert_eq!(
        library::list(&profile, Source::VideoFolders).unwrap(),
        std::slice::from_ref(&media)
    );
    assert!(library::save_queue(&profile, &clips));
    assert_eq!(library::list(&profile, Source::Queue).unwrap(), clips);
    let playlist = library::create_playlist(&profile, "Essai").unwrap();
    library::extend_playlist(&profile, &playlist, &clips).unwrap();
    assert_eq!(library::playlist_entries(&playlist).unwrap(), clips);
    let invalid = media.join("Béta 🎵.mp4\0another");
    assert!(!library::save_queue(
        &profile,
        &[clips[0].clone(), invalid.clone()]
    ));
    assert_eq!(library::list(&profile, Source::Queue).unwrap(), clips);
    assert!(library::extend_playlist(&profile, &playlist, &[invalid]).is_err());
    assert!(library::create_playlist(&profile, "Broken\0title").is_err());
    // Check a missing package without starting the player or changing installed settings.
    for engine in Engine::ALL {
        assert!(!engine.available(&root, &root.join("missing.exe")));
    }
}

//! Real native failure paths on a message-only HWND. No media can play.
use media_player_client::{Engine, Player};
use std::{
    ffi::c_void,
    path::PathBuf,
    ptr,
    time::{Duration, Instant},
};

#[link(name = "user32")]
unsafe extern "system" {
    fn CreateWindowExW(
        ex: u32,
        class: *const u16,
        title: *const u16,
        style: u32,
        x: i32,
        y: i32,
        w: i32,
        h: i32,
        parent: *mut c_void,
        menu: *mut c_void,
        instance: *mut c_void,
        data: *mut c_void,
    ) -> *mut c_void;
    fn DestroyWindow(hwnd: *mut c_void) -> i32;
}
struct MessageWindow(*mut c_void);
impl MessageWindow {
    fn new() -> Self {
        let class: Vec<u16> = "STATIC".encode_utf16().chain([0]).collect();
        let hwnd = unsafe {
            CreateWindowExW(
                0,
                class.as_ptr(),
                ptr::null(),
                0,
                0,
                0,
                0,
                0,
                -3isize as *mut c_void,
                ptr::null_mut(),
                ptr::null_mut(),
                ptr::null_mut(),
            )
        };
        assert!(!hwnd.is_null());
        Self(hwnd)
    }
}
impl Drop for MessageWindow {
    fn drop(&mut self) {
        unsafe {
            DestroyWindow(self.0);
        }
    }
}

#[test]
fn native_reports_are_private_generation_bound_and_ordered() {
    let bin = PathBuf::from(std::env::var_os("MEDIA_PLAYER_BRIDGE_DIR").unwrap());
    let runtime = std::env::var_os("MEDIA_PLAYER_DIAGNOSTIC_RUNTIME")
        .map(PathBuf::from)
        .unwrap_or_else(|| bin.parent().unwrap().parent().unwrap().to_owned());
    let scratch = PathBuf::from(std::env::var_os("MEDIA_PLAYER_TEST_ROOT").unwrap())
        .join(format!("native-diagnostic-{}", std::process::id()));
    std::fs::create_dir(&scratch).unwrap();
    let source = scratch.join("private-description-never-record.mkv");
    std::fs::write(&source, b"this is deliberately not a video").unwrap();
    let owner = MessageWindow::new();
    let player = Player::new(
        owner.0 as usize,
        &runtime,
        &scratch.join("missing-owned-worker.exe"),
    )
    .unwrap();
    assert!(player.native_diagnostic().is_none());
    let mut cursor = 0;
    for _ in 0..18 {
        assert!(!player.open(&source, Engine::Vlc));
        let observed = player.native_diagnostic().unwrap();
        assert_eq!(observed.engine, Engine::Vlc);
        assert_eq!(
            (observed.cause, observed.file, observed.function.as_str()),
            (
                "runtime-missing",
                "native/src/isolated_vlc_backend.cpp",
                "open"
            )
        );
        assert!(observed.line > 0 && observed.sequence > cursor);
        assert!(!format!("{observed:?}").contains("private-description"));
        let oldest = player.next_native_diagnostic(cursor).unwrap();
        assert_eq!(oldest.sequence, observed.sequence);
        cursor = observed.sequence;
    }
    std::thread::sleep(Duration::from_millis(30));
    let oldest = player.next_native_diagnostic(0).unwrap();
    assert!(oldest.age_ms >= 25);
    assert_eq!(oldest.missed, oldest.sequence - 1);
    assert!(oldest.missed >= 2);
    let mut count = 0;
    let mut previous = oldest.sequence - 1;
    while let Some(event) = player.next_native_diagnostic(previous) {
        assert_eq!(event.sequence, previous + 1);
        previous = event.sequence;
        count += 1;
    }
    assert_eq!(count, 16);

    // This is a real app-local LAV splitter opening a corrupt regular file.
    // It fails before any playable streams, video or audio are available.
    assert!(player.open(&source, Engine::MpcNative));
    if let Some(event) = player.native_diagnostic() {
        assert_eq!(event.engine, Engine::MpcNative);
    }
    let deadline = Instant::now() + Duration::from_secs(12);
    // There is intentionally no playback poll here. The graph reports from
    // its own apartment while the UI is between ticks.
    let event = loop {
        if let Some(event) = player.next_native_diagnostic(cursor) {
            break event;
        }
        assert!(
            Instant::now() < deadline,
            "native splitter did not report failure"
        );
        std::thread::sleep(Duration::from_millis(10));
    };
    let state = player.poll().unwrap();
    assert!(player.next_native_diagnostic(event.sequence).is_none());
    assert_eq!(event.engine, Engine::MpcNative);
    assert_eq!(event.generation, state.generation);
    assert_eq!(event.severity, "error");
    assert_eq!(
        (event.cause, event.file, event.code_domain),
        (
            "source-rejected",
            "native/src/directshow_backend.cpp",
            Some("hresult")
        )
    );
    assert!(event.code.unwrap() & 0x8000_0000 != 0);
    assert!(!format!("{event:?}").contains("private-description"));
    println!("native splitter evidence {event:?}");

    drop(player);
    let exit_source = scratch.join("exit-worker.cpp");
    let exit_worker = scratch.join("exit-worker.exe");
    std::fs::write(&exit_source, b"int main() { return 73; }\n").unwrap();
    let cc = std::env::var_os("CXX").expect("Test-Client supplies its project compiler");
    assert!(
        std::process::Command::new(cc)
            .arg("-s")
            .arg(&exit_source)
            .arg("-o")
            .arg(&exit_worker)
            .status()
            .unwrap()
            .success()
    );
    let player = Player::new(owner.0 as usize, &runtime, &exit_worker).unwrap();
    assert!(player.open(&source, Engine::Vlc));
    let deadline = Instant::now() + Duration::from_secs(12);
    let observed = loop {
        if let Some(event) = player.next_native_diagnostic(0) {
            break event;
        }
        assert!(
            Instant::now() < deadline,
            "owned process exit was not reported"
        );
        std::thread::sleep(Duration::from_millis(10));
    };
    assert_eq!(
        (
            observed.engine,
            observed.cause,
            observed.code_domain,
            observed.code
        ),
        (Engine::Vlc, "worker-exit", Some("process-exit"), Some(73))
    );
    assert_eq!(
        (observed.file, observed.function.as_str()),
        ("native/src/isolated_vlc_backend.cpp", "recordWorkerExit")
    );
    println!("owned process exit evidence {observed:?}");
    let _ = player.poll();
    player.request_shutdown();
    while !player.poll().unwrap().retired() {
        assert!(Instant::now() < deadline);
        std::thread::sleep(Duration::from_millis(10));
    }
}

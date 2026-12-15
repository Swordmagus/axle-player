use crate::{ffi::*, model::*};
use std::{
    ffi::c_void,
    marker::PhantomData,
    mem::{align_of, offset_of, size_of},
    path::{Path, PathBuf},
    ptr::{self, NonNull},
    rc::Rc,
    sync::{Arc, Condvar, Mutex},
    time::Duration,
};

// Reject malformed callback spans before creating references. The native caller
// still has to guarantee provenance, initialized storage and exclusive access
// to the context for the duration of each synchronous callback.
fn readable_span<T>(data: *const T, count: usize) -> bool {
    !data.is_null()
        && data.is_aligned()
        && count.checked_mul(size_of::<T>()).is_some_and(|bytes| {
            bytes <= isize::MAX as usize && data.addr().checked_add(bytes).is_some()
        })
}

fn numeric_action(action: Action, value: f64) -> bool {
    value.is_finite()
        && match action {
            Action::SubtitleFile | Action::Snapshot => false,
            Action::AudioTrack | Action::SubtitleTrack => {
                value.fract() == 0.0 && (f64::from(i32::MIN)..=f64::from(i32::MAX)).contains(&value)
            }
            Action::RtxSuperResolution => value == 0.0 || value == 1.0,
            _ => true,
        }
}

/// Result of waiting for a state-dirty notification (`BUG-016 / R07`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WaitOutcome {
    /// State changed; carries the latest monotonic dirty sequence number.
    Changed(u64),
    /// Wait timed out with no state change; carries the current sequence number.
    TimedOut(u64),
    /// The owning `Player` closed or was dropped; stop waiting.
    Closed,
}

#[derive(Default)]
struct StateWatchState {
    sequence: u64,
    closed: bool,
}

#[derive(Default)]
struct StateWatchInner {
    state: Mutex<StateWatchState>,
    condvar: Condvar,
}

impl StateWatchInner {
    fn notify_dirty(&self) {
        let mut guard = match self.state.lock() {
            Ok(g) => g,
            Err(poisoned) => poisoned.into_inner(),
        };
        guard.sequence = guard.sequence.wrapping_add(1);
        self.condvar.notify_all();
    }

    fn close(&self) {
        let mut guard = match self.state.lock() {
            Ok(g) => g,
            Err(poisoned) => poisoned.into_inner(),
        };
        guard.closed = true;
        guard.sequence = guard.sequence.wrapping_add(1);
        self.condvar.notify_all();
    }
}

/// Thread-safe (`Send + Sync + Clone`) event-driven dirty notifier for `ui_gpui`
/// background wakeups (`BUG-016 / R07`), keeping `ui_gpui` 100% `#![forbid(unsafe_code)]`.
#[derive(Clone)]
pub struct StateNotifier {
    inner: Arc<StateWatchInner>,
}

impl StateNotifier {
    /// Current monotonic dirty sequence number.
    pub fn sequence(&self) -> u64 {
        let guard = match self.inner.state.lock() {
            Ok(g) => g,
            Err(poisoned) => poisoned.into_inner(),
        };
        guard.sequence
    }

    /// True once the owning `Player` has shut down or dropped.
    pub fn is_closed(&self) -> bool {
        let guard = match self.inner.state.lock() {
            Ok(g) => g,
            Err(poisoned) => poisoned.into_inner(),
        };
        guard.closed
    }

    /// Manually wake waiters (e.g., on user input, window focus, or seek command).
    pub fn notify(&self) {
        self.inner.notify_dirty();
    }

    /// Sleep with 0% CPU until `sequence` advances beyond `seen_sequence`,
    /// `timeout` expires, or the `Player` closes.
    pub fn wait_for_change(&self, seen_sequence: u64, timeout: Option<Duration>) -> WaitOutcome {
        let mut guard = match self.inner.state.lock() {
            Ok(g) => g,
            Err(poisoned) => poisoned.into_inner(),
        };
        if guard.closed {
            return WaitOutcome::Closed;
        }
        if guard.sequence != seen_sequence {
            return WaitOutcome::Changed(guard.sequence);
        }
        match timeout {
            None => {
                while !guard.closed && guard.sequence == seen_sequence {
                    guard = match self.inner.condvar.wait(guard) {
                        Ok(g) => g,
                        Err(poisoned) => poisoned.into_inner(),
                    };
                }
            }
            Some(limit) => {
                let deadline = std::time::Instant::now() + limit;
                while !guard.closed && guard.sequence == seen_sequence {
                    let Some(remaining) = deadline.checked_duration_since(std::time::Instant::now())
                    else {
                        break;
                    };
                    if remaining.is_zero() {
                        break;
                    }
                    let (next_guard, wait_res) =
                        match self.inner.condvar.wait_timeout(guard, remaining) {
                            Ok(pair) => pair,
                            Err(poisoned) => poisoned.into_inner(),
                        };
                    guard = next_guard;
                    if wait_res.timed_out() {
                        break;
                    }
                }
            }
        }
        if guard.closed {
            WaitOutcome::Closed
        } else if guard.sequence != seen_sequence {
            WaitOutcome::Changed(guard.sequence)
        } else {
            WaitOutcome::TimedOut(guard.sequence)
        }
    }
}

/// # Safety
/// `context` is the raw `Arc<StateWatchInner>` pointer registered via
/// `mp_set_state_callback` and kept alive until `mp_set_state_callback(None, null)`
/// finishes in `Player::drop`. Never re-enters the bridge.
unsafe extern "C" fn on_native_state_changed(context: *mut c_void) {
    catch_ffi_callback(|| {
        if context.is_null() {
            return;
        }
        // SAFETY: bridge.cpp holds stateCallbackMutex across invocation and
        // unregistration, so the Arc reference owned by Player stays valid here.
        let inner = unsafe { &*(context.cast::<StateWatchInner>()) };
        inner.notify_dirty();
    });
}

/// # Safety
/// The bridge supplies the original, exclusively borrowed region vector and
/// a distinct BGRA allocation valid for the entire callback. Neither escapes.
unsafe extern "C" fn collect_image(
    output: *mut c_void,
    x: u32,
    y: u32,
    width: u32,
    height: u32,
    bytes: *const u8,
    length: usize,
) {
    catch_ffi_callback(|| {
        const MAX_BYTES: usize = 4096 * 2304 * 4;
        let output = output.cast::<Vec<BitmapRegion>>();
        if !readable_span(output, 1)
            || !readable_span(bytes, length)
            || width == 0
            || height == 0
            || width > 4096
            || height > 2304
            || x > 4096 - width
            || y > 2304 - height
            || length != width as usize * height as usize * 4
        {
            return;
        }
        // SAFETY: both image calls pass a local Vec<BitmapRegion> and visit it serially.
        let output = unsafe { &mut *output };
        if output.len() >= 32
            || output.iter().map(|r| r.bgra.len()).sum::<usize>() > MAX_BYTES - length
        {
            return;
        }
        // SAFETY: the native vector holds initialized pixels for this checked span.
        // Copy them while the native allocation is still alive.
        let bgra = unsafe { std::slice::from_raw_parts(bytes, length) }.to_vec();
        output.push(BitmapRegion {
            x,
            y,
            width,
            height,
            bgra,
        });
    });
}

/// Sole owner of one native Playback allocation. Every session method borrows
/// this owner until the bridge returns. Shutdown requests leave it allocated.
/// The Rc marker also keeps destruction on the window's creating thread.
pub struct Player {
    handle: NonNull<c_void>,
    watch: Arc<StateWatchInner>,
    callback_ctx: *const StateWatchInner,
    // The subclass and controller must be used and dropped on the window thread.
    _ui_thread: PhantomData<Rc<()>>,
}

#[repr(C)]
pub(crate) struct RawFormats {
    decoder: [u8; 40],
    codec: [u8; 32],
    selected_audio: i32,
    decoded_channels: i32,
    output_channels: i32,
    sample_rate: i32,
    stereo_fold: i32,
}

// Compile-time ABI checks matching `PlaybackFormats` in `ui_gpui/bridge.h` (`BUG-005`).
const _: () = {
    assert!(size_of::<RawFormats>() == 92);
    assert!(align_of::<RawFormats>() == 4);
    assert!(offset_of!(RawFormats, codec) == 40);
    assert!(offset_of!(RawFormats, selected_audio) == 72);
    assert!(offset_of!(RawFormats, stereo_fold) == 88);
};

/// Selected IDs are backend-local. Unknown or unavailable formats remain absent.
#[derive(Debug)]
pub struct ActiveFormats {
    pub selected_audio: Option<i32>,
    pub decoder: Option<String>,
    pub codec: Option<String>,
    pub decoded_channels: Option<u32>,
    pub output_channels: Option<u32>,
    pub sample_rate: Option<u32>,
    pub stereo_fold: Option<bool>,
}

impl Player {
    /// Query backend adapters compiled into the linked bridge DLL (`BUG-039 / A11`).
    pub fn compiled_adapters() -> CompiledAdapters {
        crate::model::compiled_adapters()
    }

    /// Return a `Clone + Send + Sync` event-driven wakeup notifier for background
    /// idle/paused 0 Hz waiting (`BUG-016 / R07`).
    pub fn state_notifier(&self) -> StateNotifier {
        StateNotifier {
            inner: Arc::clone(&self.watch),
        }
    }

    /// Lock-free monotonic dirty sequence number from the native controller.
    pub fn dirty_sequence(&self) -> u64 {
        // SAFETY: the live handle owns an atomic sequence counter in PlaybackController.
        unsafe { mp_dirty_sequence(self.handle.as_ptr()) }
    }

    /// Borrowed Win32 auto-reset event HANDLE signaled on playback state changes.
    /// Caller must never close this handle; valid only while `self` is alive.
    pub fn state_event_handle(&self) -> usize {
        // SAFETY: returns a borrowed HANDLE value owned by PlaybackController.
        unsafe { mp_state_event(self.handle.as_ptr()) }
    }

    /// Synchronously wait for native state changes up to `timeout` (0 = non-blocking check).
    pub fn wait_dirty(&self, seen_sequence: u64, timeout: Option<Duration>) -> bool {
        let timeout_ms = match timeout {
            None => u32::MAX,
            Some(d) => d.as_millis().min(u128::from(u32::MAX - 1)) as u32,
        };
        // SAFETY: live session waits on its owned event handle without borrowing caller memory.
        unsafe { mp_wait_dirty(self.handle.as_ptr(), seen_sequence, timeout_ms) }
    }

    /// Wake any thread blocked in `StateNotifier::wait_for_change` or `wait_dirty`.
    pub fn wake_waiters(&self) {
        self.watch.notify_dirty();
        // SAFETY: signals the controller's owned wakeup event on the live handle.
        unsafe { mp_wake_waiters(self.handle.as_ptr()) };
    }

    /// Opt-in diagnostics for the current generation. No track labels or file names.
    pub fn active_formats(&self, generation: u64) -> Option<ActiveFormats> {
        let mut raw = std::mem::MaybeUninit::<RawFormats>::uninit();
        // SAFETY: the live session writes only to this aligned repr(C) output.
        if !unsafe { mp_active_formats(self.handle.as_ptr(), generation, raw.as_mut_ptr()) } {
            return None;
        }
        // SAFETY: mp_active_formats zeroes all fields before filling them on success.
        let raw = unsafe { raw.assume_init() };
        let name = |data: &[u8]| {
            let end = data.iter().position(|&v| v == 0)?;
            (end > 0).then(|| String::from_utf8_lossy(&data[..end]).into_owned())
        };
        let count = |v: i32| (v > 0).then_some(v as u32);
        Some(ActiveFormats {
            selected_audio: (raw.selected_audio != i32::MIN).then_some(raw.selected_audio),
            decoder: name(&raw.decoder),
            codec: name(&raw.codec),
            decoded_channels: count(raw.decoded_channels),
            output_channels: count(raw.output_channels),
            sample_rate: count(raw.sample_rate),
            stereo_fold: match raw.stereo_fold {
                0 => Some(false),
                1 => Some(true),
                _ => None,
            },
        })
    }

    pub fn new(window: usize, runtime: &Path, worker: &Path) -> Result<Self, &'static str> {
        if window == 0 {
            return Err("Playback requires a window");
        }
        if !runtime.join("runtimes").is_dir() {
            return Err("The playback runtimes are missing");
        }
        let runtime = wide(runtime)?;
        let worker = wide(worker)?;
        // SAFETY: the HWND is an opaque Win32 token, never dereferenced as Rust
        // memory. The bridge checks subclass installation, copies both terminated
        // paths and returns either null or a new exclusively owned Playback.
        let handle = unsafe { mp_create(window as *mut c_void, runtime.as_ptr(), worker.as_ptr()) };
        let handle = NonNull::new(handle).ok_or("Could not initialize playback")?;
        let watch = Arc::new(StateWatchInner::default());
        let callback_ctx = Arc::into_raw(Arc::clone(&watch));
        // SAFETY: callback_ctx stays valid until Player::drop unregisters it
        // synchronously under bridge.cpp's stateCallbackMutex and then reclaims it.
        unsafe {
            mp_set_state_callback(
                handle.as_ptr(),
                Some(on_native_state_changed),
                callback_ctx.cast_mut().cast(),
            );
        }
        Ok(Self {
            handle,
            watch,
            callback_ctx,
            _ui_thread: PhantomData,
        })
    }

    pub fn set_mpc_runtime(&self, directory: &Path) -> bool {
        let Ok(directory) = wide(directory) else {
            return false;
        };
        // SAFETY: the live controller copies the terminated runtime path during this call.
        unsafe { mp_set_mpc_runtime(self.handle.as_ptr(), directory.as_ptr()) }
    }

    pub fn open(&self, path: &Path, engine: Engine) -> bool {
        let (Ok(path), Ok(engine)) = (wide(path), wide(engine.id())) else {
            return false;
        };
        // SAFETY: the controller copies both terminated paths before async dispatch.
        unsafe { mp_open(self.handle.as_ptr(), path.as_ptr(), engine.as_ptr()) }
    }

    pub fn open_disc(&self, path: &Path, engine: Engine) -> bool {
        let (Ok(path), Ok(engine)) = (wide(path), wide(engine.id())) else {
            return false;
        };
        // SAFETY: the session owns the live handle. Both nul-terminated buffers
        // outlive the call and the bridge copies them before scheduling work.
        unsafe { mp_open_disc(self.handle.as_ptr(), path.as_ptr(), engine.as_ptr()) }
    }

    /// Start a preview only after an explicit user selection in Open Media.
    pub fn preview_capture(&self, kind: crate::CaptureSource) -> bool {
        // SAFETY: the session retains its controller for this synchronous FFI
        // call. CaptureSource is a closed repr(u32) value, with no borrowed
        // buffers, callbacks or caller-owned device handles.
        unsafe { mp_preview_capture(self.handle.as_ptr(), kind as u32) }
    }

    pub fn change_engine(&self, engine: Engine) -> bool {
        let Ok(engine) = wide(engine.id()) else {
            return false;
        };
        // SAFETY: the live session reads the terminated engine ID before returning.
        unsafe { mp_switch(self.handle.as_ptr(), engine.as_ptr()) }
    }

    pub fn poll(&self) -> Option<PlaybackState> {
        let mut state = PlaybackState::default();
        // SAFETY: state is a unique repr(C) snapshot. Its surface token stays borrowed.
        unsafe { mp_poll(self.handle.as_ptr(), &mut state) }.then_some(state)
    }

    /// Latest native error (or warning) recorded in this generation.
    pub fn native_diagnostic(&self) -> Option<crate::NativeDiagnostic> {
        self.read_native_diagnostic(true, 0)
    }

    /// Oldest retained event after this sequence, including previous generations.
    pub fn next_native_diagnostic(&self, after: u64) -> Option<crate::NativeDiagnostic> {
        self.read_native_diagnostic(false, after)
    }

    fn read_native_diagnostic(&self, current: bool, after: u64) -> Option<crate::NativeDiagnostic> {
        use crate::native_diagnostic::Raw;
        let mut record = std::mem::MaybeUninit::<Raw>::uninit();
        // SAFETY: mp_native_diagnostic zeroes this exclusive repr(C) slot before
        // filling it. Decode only after success, without retaining a native pointer.
        unsafe {
            if !mp_native_diagnostic(self.handle.as_ptr(), current, after, record.as_mut_ptr()) {
                return None;
            }
            record.assume_init().decode()
        }
    }

    /// Ok(true) accepted, Ok(false) busy, Err permanent refusal.
    pub fn finish_scrub(&self, generation: u64, target: Option<f64>) -> Result<bool, &'static str> {
        if target.is_some_and(|seconds| !seconds.is_finite()) {
            return Err("Playback rejected the operation");
        }
        // SAFETY: the live session receives only scalars, with resume selecting
        // whether the finite target is used. The controller verifies generation.
        match unsafe {
            mp_finish_scrub(
                self.handle.as_ptr(),
                generation,
                target.unwrap_or_default(),
                target.is_none(),
            )
        } {
            1 => Ok(true),
            0 => Ok(false),
            _ => Err("Playback rejected the operation"),
        }
    }

    pub fn host_startup_failed(&self, generation: u64) -> bool {
        // SAFETY: this reads the live controller's startup status for a scalar generation.
        unsafe { mp_host_startup_failed(self.handle.as_ptr(), generation) }
    }

    pub fn scrub(&self, generation: u64, seconds: f64, final_target: bool) -> bool {
        if !seconds.is_finite() {
            return false;
        }
        // SAFETY: the bridge bounds the finite target to the active generation's duration.
        unsafe { mp_scrub(self.handle.as_ptr(), generation, seconds, final_target) }
    }

    pub fn refine_scrub(&self, generation: u64, seconds: f64) -> bool {
        if !seconds.is_finite() {
            return false;
        }
        // SAFETY: the live controller checks the settled scalar target and generation.
        unsafe { mp_refine_scrub(self.handle.as_ptr(), generation, seconds) }
    }

    pub fn seek_pending(&self, generation: u64) -> bool {
        // SAFETY: the borrowed session owns the seek state queried by generation.
        unsafe { mp_seek_pending(self.handle.as_ptr(), generation) }
    }

    pub fn command(&self, action: Action, value: f64) -> bool {
        if !numeric_action(action, value) {
            return false;
        }
        // SAFETY: the validated repr(u32) action accepts a null path and scalar payload.
        unsafe { mp_action(self.handle.as_ptr(), action, value, ptr::null()) }
    }

    /// A positive result means the controller accepted or submitted a request.
    /// It does not establish an observed timing change on the output device.
    pub fn request_delay(
        &self,
        state: &PlaybackState,
        engine: Engine,
        target: DelayTarget,
        ms: i32,
    ) -> bool {
        target.available(engine, state)
            && self.session_command(state.generation, target.action(), ms.into())
    }

    pub fn session_command(&self, generation: u64, action: Action, value: f64) -> bool {
        if !numeric_action(action, value) {
            return false;
        }
        // SAFETY: no path is required. Native dispatch checks the scalar generation.
        unsafe { mp_session_action(self.handle.as_ptr(), generation, action, value, ptr::null()) }
    }

    pub fn command_with_path(&self, generation: u64, action: Action, path: &Path) -> bool {
        if !matches!(action, Action::SubtitleFile | Action::Snapshot) || path.as_os_str().is_empty()
        {
            return false;
        }
        let Ok(path) = wide(path) else {
            return false;
        };
        // SAFETY: the subtitle or snapshot command consumes the terminated path
        // during dispatch and retains no pointer into the caller's buffer.
        unsafe { mp_session_action(self.handle.as_ptr(), generation, action, 0.0, path.as_ptr()) }
    }

    pub fn tracks(&self, audio: bool) -> Vec<Track> {
        /// # Safety
        /// mp_tracks supplies an exclusive track vector and a separate live
        /// Windows wchar_t array for each serial call.
        unsafe extern "C" fn collect(
            output: *mut c_void,
            id: i32,
            text: *const u16,
            len: usize,
            selected: bool,
        ) {
            catch_ffi_callback(|| {
                let output = output.cast::<Vec<Track>>();
                if !readable_span(output, 1) || !readable_span(text, len) {
                    return;
                }
                // SAFETY: mp_tracks preserves the context and the checked name span
                // refers to one immutable std::wstring until this callback returns.
                let (tracks, label) =
                    unsafe { (&mut *output, std::slice::from_raw_parts(text, len)) };
                tracks.push(Track {
                    id,
                    label: String::from_utf16_lossy(label),
                    selected,
                });
            });
        }
        let mut tracks = Vec::new();
        // SAFETY: the local Vec<Track> is exclusively available to collect until
        // mp_tracks finishes. The bridge retains neither callback nor context.
        unsafe {
            mp_tracks(
                self.handle.as_ptr(),
                audio,
                collect,
                (&raw mut tracks).cast(),
            )
        };
        tracks
    }

    /// None leaves the visible cue unchanged. An empty string clears it once.
    pub fn subtitle_update(&self, cursor: &mut u64) -> Option<String> {
        let mut text = [0u16; 4096];
        let mut length = 0;
        // SAFETY: cursor, text and length are disjoint writable outputs. Native
        // copying receives the exact capacity in UTF-16 units and is synchronous.
        let changed = unsafe {
            mp_subtitle_update(
                self.handle.as_ptr(),
                cursor,
                text.as_mut_ptr(),
                text.len(),
                &mut length,
            )
        };
        changed.then(|| String::from_utf16_lossy(&text[..length.min(text.len())]))
    }

    pub fn subtitle(&self) -> String {
        let mut text = [0u16; 4096];
        // SAFETY: the bridge copies at most text.len() units to this unique buffer.
        let length = unsafe { mp_subtitle(self.handle.as_ptr(), text.as_mut_ptr(), text.len()) };
        String::from_utf16_lossy(&text[..length.min(text.len())])
    }

    /// None preserves the current picture. Some(None) clears it.
    /// Reset the cached serial when changing files, engines or sessions.
    pub fn bitmap_subtitle(&self, current: u64) -> Option<Option<BitmapSubtitle>> {
        let mut picture = SubtitlePicture::default();
        let mut regions: Vec<BitmapRegion> = Vec::new();
        // SAFETY: the separate repr(C) picture and vector live through all serial
        // visits. collect_image copies each region before native storage expires.
        unsafe {
            mp_subtitle_picture(
                self.handle.as_ptr(),
                current,
                &mut picture,
                collect_image,
                (&raw mut regions).cast(),
            );
        }
        (picture.serial != current).then(|| {
            let valid = picture.serial != 0
                && picture.width <= 4096
                && picture.height <= 2304
                && !regions.is_empty()
                && regions.iter().all(|region| {
                    region.x + region.width <= picture.width
                        && region.y + region.height <= picture.height
                });
            valid.then_some(BitmapSubtitle {
                serial: picture.serial,
                width: picture.width,
                height: picture.height,
                regions,
            })
        })
    }

    pub fn navigation(&self) -> Option<Navigation> {
        /// # Safety
        /// mp_navigation passes our unique three-group context and a separate
        /// UTF-16 string that remains readable until this invocation returns.
        unsafe extern "C" fn collect(
            output: *mut c_void,
            group: u32,
            id: i32,
            text: *const u16,
            len: usize,
            selected: bool,
        ) {
            catch_ffi_callback(|| {
                let output = output.cast::<[Vec<Track>; 3]>();
                if !readable_span(output, 1) || !readable_span(text, len) {
                    return;
                }
                // SAFETY: only this serial visitor accesses the original tracks array.
                let groups = unsafe { &mut *output };
                if let Some(tracks) = groups.get_mut(group as usize) {
                    // SAFETY: native track.name owns this checked span for the callback.
                    let label = unsafe { std::slice::from_raw_parts(text, len) };
                    tracks.push(Track {
                        id,
                        label: String::from_utf16_lossy(label),
                        selected,
                    });
                }
            });
        }
        let mut choices = Navigation::default();
        // SAFETY: the repr(C) state and array context are disjoint. Native code
        // synchronously enumerates the cached choices without retaining either.
        unsafe {
            mp_navigation(
                self.handle.as_ptr(),
                &mut choices.state,
                collect,
                (&raw mut choices.tracks).cast(),
            )
        }
        .then_some(choices)
    }

    pub fn navigate(&self, choices: &Navigation, kind: NavigationKind, id: i32) -> bool {
        if matches!(kind, NavigationKind::DiscMenu)
            && !(DiscAction::Activate as i32..=DiscAction::Popup as i32).contains(&id)
        {
            return false;
        }
        // SAFETY: dispatch copies the scalar IDs and repr(u32) kind. Native
        // code verifies generation before consulting the cached navigation.
        unsafe {
            mp_navigate(
                self.handle.as_ptr(),
                choices.state.generation,
                kind,
                id,
                choices.state.title,
            )
        }
    }

    pub fn chrome(
        &self,
        eligible: bool,
        protect: bool,
        pointer_over: bool,
        activity: bool,
    ) -> ChromeFrame {
        let mut frame = ChromeFrame::default();
        // SAFETY: the live session writes one repr(C) frame to our exclusive slot.
        unsafe {
            mp_chrome(
                self.handle.as_ptr(),
                eligible,
                protect,
                pointer_over,
                activity,
                &mut frame,
            )
        };
        frame
    }

    pub fn request_shutdown(&self) {
        self.watch.close();
        // SAFETY: mp_shutdown signals the controller and leaves ownership with Drop.
        unsafe { mp_shutdown(self.handle.as_ptr()) }
    }

    pub fn set_window_pin(&self, pinned: bool) -> bool {
        // SAFETY: the session runs on the window thread. The native subclass clears
        // its HWND when destroyed and mp_set_window_pin checks it before use.
        unsafe { mp_set_window_pin(self.handle.as_ptr(), pinned) }
    }

    pub fn apply_equalizer(&self, generation: u64, equalizer: &EqualizerConfig) -> bool {
        // SAFETY: the bridge copies and validates the borrowed repr(C) bands
        // before submitting the independent settings to the engine.
        unsafe { mp_apply_equalizer(self.handle.as_ptr(), generation, equalizer) }
    }

    pub fn equalizer_result(&self, generation: u64) -> Option<bool> {
        // SAFETY: polling the session-owned future returns only a scalar status.
        match unsafe { mp_poll_equalizer(self.handle.as_ptr(), generation) } {
            0 => None,
            1 => Some(true),
            _ => Some(false),
        }
    }

    pub fn recent_media(root: &Path, opened: Option<&Path>) -> Vec<PathBuf> {
        /// # Safety
        /// mp_recent_media passes our exclusive paths vector and one separate
        /// initialized std::wstring buffer for the duration of each call.
        unsafe extern "C" fn visit(output: *mut c_void, value: *const u16, length: usize) {
            catch_ffi_callback(|| {
                use std::os::windows::ffi::OsStringExt;
                let output = output.cast::<Vec<PathBuf>>();
                if !readable_span(output, 1) || length == 0 || !readable_span(value, length) {
                    return;
                }
                // SAFETY: callbacks are serial and the original vector is still live.
                let paths = unsafe { &mut *output };
                // SAFETY: the checked span belongs to one native recent entry. Copy
                // it before the callback returns, rejecting embedded path terminators.
                let value = unsafe { std::slice::from_raw_parts(value, length) };
                if paths.len() < 30 && !value.contains(&0) {
                    paths.push(std::ffi::OsString::from_wide(value).into());
                }
            });
        }
        let (Ok(root), Ok(opened)) = (wide(root), opened.map(wide).transpose()) else {
            return Vec::new();
        };
        let mut paths: Vec<PathBuf> = Vec::new();
        // SAFETY: terminated paths and unique vector outlive the synchronous
        // enumeration. A null opened pointer requests read-only history.
        unsafe {
            mp_recent_media(
                root.as_ptr(),
                opened.as_ref().map_or(ptr::null(), WideBuf::as_ptr),
                visit,
                (&raw mut paths).cast(),
            );
        }
        paths
    }

    pub fn thumbnail(path: &Path) -> Option<BitmapRegion> {
        let mut images: Vec<BitmapRegion> = Vec::new();
        let path = wide(path).ok()?;
        // SAFETY: the terminated file path and exclusive vector stay live until
        // the synchronous thumbnail visitor finishes copying native pixels.
        unsafe { mp_thumbnail(path.as_ptr(), 224, collect_image, (&raw mut images).cast()) }
            .then(|| images.pop())
            .flatten()
            .filter(|image| {
                image.x == 0 && image.y == 0 && image.width <= 512 && image.height <= 512
            })
    }

    pub fn loop_action(&self, action: LoopAction, markers: &mut LoopMarkers) -> bool {
        // SAFETY: the closed repr(u32) command updates one unique repr(C) marker record.
        unsafe { mp_loop(self.handle.as_ptr(), action, markers) }
    }

    pub fn parse_time(text: &str, duration: f64) -> Option<f64> {
        if !duration.is_finite() {
            return None;
        }
        let text = wide(text).ok()?;
        let mut seconds = 0.0;
        // SAFETY: a terminated input and a distinct writable f64 live through parsing.
        unsafe { mp_parse_time(text.as_ptr(), duration, &mut seconds) }.then_some(seconds)
    }

    pub fn trace(&self, path: &Path) {
        if let Ok(path) = wide(path) {
            // SAFETY: GeometryTrace owns a copy of this terminated path after return.
            unsafe { mp_trace(self.handle.as_ptr(), path.as_ptr()) }
        }
    }

    pub fn trace_f11(&self) {
        // SAFETY: only the live session's trace and window are accessed on the UI thread.
        unsafe { mp_trace_f11(self.handle.as_ptr()) }
    }
}

impl Drop for Player {
    fn drop(&mut self) {
        self.watch.close();
        // SAFETY: unregister callback synchronously under bridge.cpp's mutex so
        // no concurrent worker can touch callback_ctx after this call returns.
        unsafe { mp_set_state_callback(self.handle.as_ptr(), None, ptr::null_mut()) };
        // SAFETY: callback_ctx was produced once by Arc::into_raw in Player::new
        // and is no longer referenced by the native bridge.
        unsafe { drop(Arc::from_raw(self.callback_ctx)) };
        // SAFETY: this is the sole owner returned by mp_create, still on the
        // window thread. Destruction removes the subclass and frees it exactly once.
        unsafe { mp_destroy(self.handle.as_ptr()) }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn state_notifier_wakes_cross_thread_and_closes_cleanly() {
        let inner = Arc::new(StateWatchInner::default());
        let notifier = StateNotifier {
            inner: Arc::clone(&inner),
        };
        assert_eq!(notifier.sequence(), 0);
        assert_eq!(
            notifier.wait_for_change(0, Some(Duration::from_millis(5))),
            WaitOutcome::TimedOut(0)
        );
        let worker_notifier = notifier.clone();
        let handle = std::thread::spawn(move || {
            std::thread::sleep(Duration::from_millis(10));
            worker_notifier.notify();
        });
        assert_eq!(
            notifier.wait_for_change(0, Some(Duration::from_secs(2))),
            WaitOutcome::Changed(1)
        );
        handle.join().unwrap();
        inner.close();
        assert!(notifier.is_closed());
        assert_eq!(notifier.wait_for_change(1, None), WaitOutcome::Closed);
    }

    #[test]
    fn callback_spans_require_alignment_and_representable_addresses() {
        let text = [1u16, 2];
        assert!(readable_span(text.as_ptr(), text.len()));
        assert!(!readable_span(ptr::null::<u16>(), 0));
        assert!(!readable_span(ptr::without_provenance::<u16>(1), 1));
        assert!(!readable_span(text.as_ptr(), usize::MAX));
        assert!(!readable_span(text.as_ptr(), isize::MAX as usize / 2 + 1));
        assert!(!readable_span(ptr::without_provenance::<u8>(usize::MAX), 1));
    }

    #[test]
    fn scalar_commands_require_the_correct_payload() {
        for value in [f64::INFINITY, f64::NEG_INFINITY, f64::NAN] {
            assert!(!numeric_action(Action::Seek, value));
        }
        for action in [Action::AudioTrack, Action::SubtitleTrack] {
            assert!(numeric_action(action, -1.0));
            assert!(numeric_action(action, f64::from(i32::MAX)));
            assert!(!numeric_action(action, f64::from(i32::MIN) - 1.0));
            assert!(!numeric_action(action, f64::from(i32::MAX) + 1.0));
            assert!(!numeric_action(action, 1.5));
        }
        assert!(numeric_action(Action::RtxSuperResolution, 1.0));
        assert!(!numeric_action(Action::RtxSuperResolution, 2.0));
        assert!(!numeric_action(Action::SubtitleFile, 0.0));
        assert!(!numeric_action(Action::Snapshot, 0.0));
        assert!(numeric_action(Action::Seek, 0.25));
    }

    #[test]
    fn visitor_checks_the_span_and_owns_the_bgra_bytes() {
        let mut regions: Vec<BitmapRegion> = Vec::new();
        let out = (&raw mut regions).cast();
        let mut bgra = [10, 20, 30, 40];
        // SAFETY: out is exclusively borrowed for these serial calls. The null
        // and mismatched spans must be rejected before reading any pixel bytes.
        unsafe {
            collect_image(out, 0, 0, 1, 1, ptr::null(), 4);
            collect_image(out, 0, 0, u32::MAX, 2, bgra.as_ptr(), 4);
            collect_image(out, 0, 0, 2, 1, bgra.as_ptr(), 4);
            collect_image(out, 4096, 0, 1, 1, bgra.as_ptr(), 4);
            collect_image(out, 0, 2304, 1, 1, bgra.as_ptr(), 4);
            collect_image(out, 4, 3, 1, 1, bgra.as_ptr(), 4);
        }
        assert_eq!(regions.len(), 1);
        bgra.fill(0);
        let region = regions.pop().unwrap();
        assert_eq!((region.x, region.y), (4, 3));
        assert_eq!(region.into_rgba(), [30, 20, 10, 40]);
    }
}

use crate::{ffi::*, model::*};
use std::{
    ffi::c_void,
    marker::PhantomData,
    path::{Path, PathBuf},
    ptr::{self, NonNull},
    rc::Rc,
};

// The native subtitle decoder limits a canvas to 4096 x 2304, with at most
// 32 regions and that many pixels in total. Thumbnails fit within 512 x 512.
unsafe extern "C" fn collect_image(
    output: *mut c_void,
    x: u32,
    y: u32,
    width: u32,
    height: u32,
    bytes: *const u8,
    length: usize,
) {
    const MAX_BYTES: usize = 4096 * 2304 * 4;
    if output.is_null()
        || bytes.is_null()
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
    // mp_thumbnail and mp_subtitle_picture call this visitor synchronously.
    let output = unsafe { &mut *output.cast::<Vec<BitmapRegion>>() };
    if output.len() >= 32 || output.iter().map(|r| r.bgra.len()).sum::<usize>() > MAX_BYTES - length
    {
        return;
    }
    let bgra = unsafe { std::slice::from_raw_parts(bytes, length) }.to_vec();
    output.push(BitmapRegion {
        x,
        y,
        width,
        height,
        bgra,
    });
}

pub struct Player {
    handle: NonNull<c_void>,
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

const _: () = assert!(std::mem::size_of::<RawFormats>() == 92);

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
    /// Opt-in diagnostics for the current generation. No track labels or file names.
    pub fn active_formats(&self, generation: u64) -> Option<ActiveFormats> {
        let mut raw = std::mem::MaybeUninit::<RawFormats>::uninit();
        if !unsafe { mp_active_formats(self.handle.as_ptr(), generation, raw.as_mut_ptr()) } {
            return None;
        }
        // The bridge initializes the entire structure on success.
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
        if !runtime.join("runtimes").is_dir() {
            return Err("The playback runtimes are missing");
        }
        let runtime = wide(runtime)?;
        let worker = wide(worker)?;
        let handle = unsafe { mp_create(window as *mut c_void, runtime.as_ptr(), worker.as_ptr()) };
        Ok(Self {
            handle: NonNull::new(handle).ok_or("Could not initialize playback")?,
            _ui_thread: PhantomData,
        })
    }

    pub fn set_mpc_runtime(&self, directory: &Path) -> bool {
        let Ok(directory) = wide(directory) else {
            return false;
        };
        unsafe { mp_set_mpc_runtime(self.handle.as_ptr(), directory.as_ptr()) }
    }

    pub fn open(&self, path: &Path, engine: Engine) -> bool {
        let (Ok(path), Ok(engine)) = (wide(path), wide(engine.id())) else {
            return false;
        };
        unsafe { mp_open(self.handle.as_ptr(), path.as_ptr(), engine.as_ptr()) }
    }

    pub fn open_disc(&self, path: &Path, engine: Engine) -> bool {
        let (Ok(path), Ok(engine)) = (wide(path), wide(engine.id())) else {
            return false;
        };
        unsafe { mp_open_disc(self.handle.as_ptr(), path.as_ptr(), engine.as_ptr()) }
    }

    pub fn change_engine(&self, engine: Engine) -> bool {
        let Ok(engine) = wide(engine.id()) else {
            return false;
        };
        unsafe { mp_switch(self.handle.as_ptr(), engine.as_ptr()) }
    }

    pub fn poll(&self) -> Option<PlaybackState> {
        let mut state = PlaybackState::default();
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
        unsafe {
            if !mp_native_diagnostic(self.handle.as_ptr(), current, after, record.as_mut_ptr()) {
                return None;
            }
            record.assume_init().decode()
        }
    }

    /// Ok(true) accepted, Ok(false) busy, Err permanent refusal.
    pub fn finish_scrub(&self, generation: u64, target: Option<f64>) -> Result<bool, &'static str> {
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
        unsafe { mp_host_startup_failed(self.handle.as_ptr(), generation) }
    }

    pub fn scrub(&self, generation: u64, seconds: f64, final_target: bool) -> bool {
        unsafe { mp_scrub(self.handle.as_ptr(), generation, seconds, final_target) }
    }

    pub fn refine_scrub(&self, generation: u64, seconds: f64) -> bool {
        unsafe { mp_refine_scrub(self.handle.as_ptr(), generation, seconds) }
    }

    pub fn seek_pending(&self, generation: u64) -> bool {
        unsafe { mp_seek_pending(self.handle.as_ptr(), generation) }
    }

    pub fn command(&self, action: Action, value: f64) -> bool {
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
        unsafe { mp_session_action(self.handle.as_ptr(), generation, action, value, ptr::null()) }
    }

    pub fn command_with_path(&self, generation: u64, action: Action, path: &Path) -> bool {
        let Ok(path) = wide(path) else {
            return false;
        };
        unsafe { mp_session_action(self.handle.as_ptr(), generation, action, 0.0, path.as_ptr()) }
    }

    pub fn tracks(&self, audio: bool) -> Vec<Track> {
        unsafe extern "C" fn collect(
            output: *mut c_void,
            id: i32,
            text: *const u16,
            len: usize,
            selected: bool,
        ) {
            if output.is_null() || text.is_null() || len > isize::MAX as usize / 2 {
                return;
            }
            let (tracks, label) = unsafe {
                (
                    &mut *output.cast::<Vec<Track>>(),
                    std::slice::from_raw_parts(text, len),
                )
            };
            tracks.push(Track {
                id,
                label: String::from_utf16_lossy(label),
                selected,
            });
        }
        let mut tracks = Vec::new();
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
        let length = unsafe { mp_subtitle(self.handle.as_ptr(), text.as_mut_ptr(), text.len()) };
        String::from_utf16_lossy(&text[..length.min(text.len())])
    }

    /// None preserves the current picture. Some(None) clears it.
    /// Reset the cached serial when changing files, engines or sessions.
    pub fn bitmap_subtitle(&self, current: u64) -> Option<Option<BitmapSubtitle>> {
        let mut picture = SubtitlePicture::default();
        let mut regions: Vec<BitmapRegion> = Vec::new();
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
            (picture.serial != 0 && !regions.is_empty()).then_some(BitmapSubtitle {
                serial: picture.serial,
                width: picture.width,
                height: picture.height,
                regions,
            })
        })
    }

    pub fn navigation(&self) -> Option<Navigation> {
        unsafe extern "C" fn collect(
            output: *mut c_void,
            group: u32,
            id: i32,
            text: *const u16,
            len: usize,
            selected: bool,
        ) {
            if output.is_null() || text.is_null() || len > isize::MAX as usize / 2 {
                return;
            }
            let groups = unsafe { &mut *output.cast::<[Vec<Track>; 3]>() };
            if let Some(tracks) = groups.get_mut(group as usize) {
                let label = unsafe { std::slice::from_raw_parts(text, len) };
                tracks.push(Track {
                    id,
                    label: String::from_utf16_lossy(label),
                    selected,
                });
            }
        }
        let mut choices = Navigation::default();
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
        unsafe { mp_shutdown(self.handle.as_ptr()) }
    }

    pub fn set_window_pin(&self, pinned: bool) -> bool {
        unsafe { mp_set_window_pin(self.handle.as_ptr(), pinned) }
    }

    pub fn apply_equalizer(&self, generation: u64, equalizer: &EqualizerConfig) -> bool {
        unsafe { mp_apply_equalizer(self.handle.as_ptr(), generation, equalizer) }
    }

    pub fn equalizer_result(&self, generation: u64) -> Option<bool> {
        match unsafe { mp_poll_equalizer(self.handle.as_ptr(), generation) } {
            0 => None,
            1 => Some(true),
            _ => Some(false),
        }
    }

    pub fn recent_media(root: &Path, opened: Option<&Path>) -> Vec<PathBuf> {
        unsafe extern "C" fn visit(output: *mut c_void, value: *const u16, length: usize) {
            use std::os::windows::ffi::OsStringExt;
            if output.is_null()
                || value.is_null()
                || length == 0
                || length > isize::MAX as usize / 2
            {
                return;
            }
            let paths = unsafe { &mut *output.cast::<Vec<PathBuf>>() };
            let value = unsafe { std::slice::from_raw_parts(value, length) };
            paths.push(std::ffi::OsString::from_wide(value).into());
        }
        let (Ok(root), Ok(opened)) = (wide(root), opened.map(wide).transpose()) else {
            return Vec::new();
        };
        let mut paths: Vec<PathBuf> = Vec::new();
        unsafe {
            mp_recent_media(
                root.as_ptr(),
                opened.as_ref().map_or(ptr::null(), |path| path.as_ptr()),
                visit,
                (&raw mut paths).cast(),
            );
        }
        paths
    }

    pub fn thumbnail(path: &Path) -> Option<BitmapRegion> {
        let mut images: Vec<BitmapRegion> = Vec::new();
        let path = wide(path).ok()?;
        unsafe { mp_thumbnail(path.as_ptr(), 224, collect_image, (&raw mut images).cast()) }
            .then(|| images.pop())
            .flatten()
    }

    pub fn loop_action(&self, action: LoopAction, markers: &mut LoopMarkers) -> bool {
        unsafe { mp_loop(self.handle.as_ptr(), action, markers) }
    }

    pub fn parse_time(text: &str, duration: f64) -> Option<f64> {
        let text = wide(text).ok()?;
        let mut seconds = 0.0;
        unsafe { mp_parse_time(text.as_ptr(), duration, &mut seconds) }.then_some(seconds)
    }

    pub fn trace(&self, path: &Path) {
        if let Ok(path) = wide(path) {
            unsafe { mp_trace(self.handle.as_ptr(), path.as_ptr()) }
        }
    }

    pub fn trace_f11(&self) {
        unsafe { mp_trace_f11(self.handle.as_ptr()) }
    }
}

impl Drop for Player {
    fn drop(&mut self) {
        unsafe { mp_destroy(self.handle.as_ptr()) }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn visitor_checks_the_span_and_owns_the_bgra_bytes() {
        let mut regions: Vec<BitmapRegion> = Vec::new();
        let out = (&raw mut regions).cast();
        let mut bgra = [10, 20, 30, 40];
        unsafe {
            collect_image(out, 0, 0, 1, 1, ptr::null(), 4);
            collect_image(out, 0, 0, u32::MAX, 2, bgra.as_ptr(), 4);
            collect_image(out, 0, 0, 2, 1, bgra.as_ptr(), 4);
            collect_image(out, 4, 3, 1, 1, bgra.as_ptr(), 4);
        }
        assert_eq!(regions.len(), 1);
        bgra.fill(0);
        let region = regions.pop().unwrap();
        assert_eq!((region.x, region.y), (4, 3));
        assert_eq!(region.into_rgba(), [30, 20, 10, 40]);
    }
}

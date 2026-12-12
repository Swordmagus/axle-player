//! File picker, direct files and drop share one ordered, bounded expansion.
//! Library and playlist selection still own their original playback slots.
use super::*;
use std::sync::atomic::{AtomicBool, Ordering};

const MAX_FILES: usize = 10_000;
const MAX_VISITED: usize = 50_000;

fn playlist(path: &Path) -> bool {
    SourceKind::of(path, false) == SourceKind::Local
        && path
            .extension()
            .is_some_and(|e| e.eq_ignore_ascii_case("m3u") || e.eq_ignore_ascii_case("m3u8"))
}

pub(super) fn droppable(files: &[PathBuf]) -> bool {
    !files.is_empty()
        && files.len() <= MAX_FILES
        && files
            .iter()
            .all(|p| media_extension(p).is_some() || playlist(p))
}

fn expand(
    paths: Vec<PathBuf>,
    folder: bool,
    cancelled: &AtomicBool,
) -> Result<Vec<PathBuf>, &'static str> {
    let mut files = Vec::new();
    let mut visits = 0;
    let mut filtered = false;
    if paths.len() > MAX_FILES {
        return Err("Open up to 10,000 items at once.");
    }
    for path in paths {
        if cancelled.load(Ordering::Relaxed) {
            return Err("Import cancelled.");
        }
        if folder {
            let entries = fs::read_dir(path)
                .map_err(|_| "Could not access this folder. No files were opened.")?;
            for entry in entries {
                if cancelled.load(Ordering::Relaxed) {
                    return Err("Import cancelled.");
                }
                visits += 1;
                if visits > MAX_VISITED {
                    return Err(
                        "This folder has more than 50,000 entries. Choose a smaller folder.",
                    );
                }
                let entry =
                    entry.map_err(|_| "Could not read the entire folder. No files were opened.")?;
                if entry
                    .file_type()
                    .map_err(|_| "Could not read an entry in the folder.")?
                    .is_file()
                {
                    let path = entry.path();
                    if media_extension(&path).is_some() {
                        files.push(path);
                    } else {
                        filtered = true;
                    }
                }
                if files.len() > MAX_FILES {
                    return Err(
                        "This folder has over 10,000 media files. Choose a smaller folder.",
                    );
                }
            }
        } else if playlist(&path) {
            let entries = library::playlist_entries(&path)
                .filter(|list| !list.is_empty())
                .ok_or("Could not read the complete playlist. No items were opened.")?;
            PlayQueue::check_size(files.len().saturating_add(entries.len()))?;
            files.extend(entries);
        } else {
            PlayQueue::check_size(files.len() + 1)?;
            files.push(path);
        }
    }
    if folder {
        files.sort();
    }
    if files.is_empty() {
        return Err(if filtered {
            "This folder has no supported audio or video files."
        } else {
            "There are no files in this folder."
        });
    }
    Ok(files)
}

impl MediaApp {
    pub(super) fn cancel_import(&mut self) {
        if let Some(token) = self.import_cancel.take() {
            token.store(true, Ordering::Relaxed);
        }
    }

    pub(super) fn import_files(
        &mut self,
        paths: Vec<PathBuf>,
        folder: bool,
        cx: &mut Context<Self>,
    ) {
        self.cancel_import();
        self.route_work.cancel();
        self.open_request = self.open_request.wrapping_add(1);
        self.picker_open = false;
        let id = self.open_request;
        if !folder && !paths.iter().any(|p| playlist(p)) {
            self.open(paths, cx);
            return;
        }
        let stop = Arc::new(AtomicBool::new(false));
        self.import_cancel = Some(stop.clone());
        let task = cx
            .background_executor()
            .spawn(async move { expand(paths, folder, &stop) });
        cx.spawn(async move |entity, cx| {
            let outcome = task.await;
            let _ = entity.update(cx, |view, cx| {
                if view.closing || view.open_request != id || view.import_cancel.take().is_none() {
                    return;
                }
                match outcome {
                    Ok(files) => view.open(files, cx),
                    Err(reason) => {
                        view.error = Some(view.reports.issue(
                            "library",
                            "MediaApp::import_files",
                            reason,
                        ))
                    }
                }
                cx.notify();
            });
        })
        .detach();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn consistent_extensions_and_import_limits() {
        for name in ["x.FLV", "x.ogv", "x.MTS", "x.vob", "x.mp4"] {
            assert_eq!(media_extension(Path::new(name)), Some(true));
            assert!(droppable(&[name.into()]));
        }
        assert!(playlist(Path::new("list.M3U8")));
        assert!(!playlist(Path::new("https://example.invalid/live.m3u8")));
        let cancelled = AtomicBool::new(false);
        let files = vec![PathBuf::from("x.wav"); MAX_FILES + 1];
        assert!(expand(files, false, &cancelled).is_err());
        cancelled.store(true, Ordering::Relaxed);
        assert!(expand(vec!["list.m3u".into()], false, &cancelled).is_err());
    }
}

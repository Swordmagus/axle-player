//! Record an opening only after the same generation starts playback.
//! The disk writer owns no UI state. A queue edit or a privacy toggle
//! crosses a barrier so an older automatic save cannot undo it.
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use super::*;
use std::{
    path::PathBuf,
    sync::mpsc::{self, Receiver, SyncSender},
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};

pub(super) struct Opening {
    pub generation: u64,
    pub queue: OpenQueue,
    pub revision: u64,
}

pub(crate) fn evaluate_opening_guards(
    open_generation: u64,
    active_generation: u64,
    open_revision: u64,
    active_revision: u64,
) -> (bool, bool) {
    let generation_ok = open_generation == active_generation;
    let queue_ok = generation_ok && open_revision == active_revision;
    (generation_ok, queue_ok)
}

struct Update {
    root: PathBuf,
    opened: Option<PathBuf>,
    queue: Option<Vec<PathBuf>>,
}

struct ResultEvent {
    outcome: Option<bool>,
    opened: Option<PathBuf>,
    elapsed: Duration,
}

#[derive(Default)]
pub(super) struct Writer {
    channel: Option<SyncSender<Update>>,
    worker: Option<JoinHandle<()>>,
    results: Option<Receiver<ResultEvent>>,
    outstanding: usize,
}

impl Writer {
    fn submit(&mut self, job: Update) -> bool {
        if self.channel.is_none() {
            let (send, receive) = mpsc::sync_channel::<Update>(8);
            let (done, results) = mpsc::channel();
            let Ok(worker) = thread::Builder::new()
                .name("Playback profile".into())
                .spawn(move || {
                    for job in receive {
                        let started = Instant::now();
                        let mut outcome = None;
                        for delay in [0, 20, 60] {
                            if delay > 0 {
                                thread::sleep(Duration::from_millis(delay));
                            }
                            outcome = library::commit_playback(
                                &job.root,
                                job.opened.as_deref(),
                                job.queue.as_deref(),
                            );
                            if outcome.is_some() {
                                break;
                            }
                        }
                        let _ = done.send(ResultEvent {
                            outcome,
                            opened: job.opened,
                            elapsed: started.elapsed(),
                        });
                    }
                })
            else {
                return false;
            };
            self.worker = Some(worker);
            self.channel = Some(send);
            self.results = Some(results);
        }
        if self
            .channel
            .as_ref()
            .is_some_and(|tx| tx.try_send(job).is_ok())
        {
            self.outstanding += 1;
            return true;
        }
        false
    }
}

impl Drop for Writer {
    fn drop(&mut self) {
        self.channel.take();
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

impl MediaApp {
    fn push_recent(&mut self, path: PathBuf) {
        self.recent.retain(|entry| *entry != path);
        self.recent.insert(0, path);
        self.recent.truncate(30);
    }

    pub(super) fn confirm_open(&mut self, generation: u64) {
        let Some(open) = self.pending_open.take() else {
            return;
        };
        let (generation_ok, queue_ok) = evaluate_opening_guards(
            open.generation,
            generation,
            open.revision,
            self.browser.queue_revision(),
        );
        if !generation_ok {
            return;
        }
        let Some(path) = self.current.clone() else {
            return;
        };
        if matches!(open.queue, OpenQueue::Preview(_) | OpenQueue::Stream) {
            // A live source can carry a private endpoint or signed URL. Keep
            // the file queue intact and never advance it on a live-source EOF.
            self.end_of_item.stop();
            return;
        }
        let queue = if let OpenQueue::WithSubtitle(subtitle) = open.queue {
            if self.player.as_ref().is_none_or(|player| !player.command_with_path(
                generation, Action::SubtitleFile, &subtitle,
            )) {
                self.error = Some(self.reports.issue("playback", "MediaApp::confirm_open",
                    "The file opened, but the subtitle could not be added."));
            }
            OpenQueue::Replace(vec![path.clone()])
        } else {
            open.queue
        };
        let mut replace = false;
        if queue_ok {
            match queue {
                _ if self.disc => {
                    self.queue.clear();
                    replace = true;
                }
                OpenQueue::Replace(paths) => {
                    self.queue.replace(paths);
                    self.record_slot("queue-start");
                    replace = true;
                }
                OpenQueue::Select(slot) if self.queue.get(slot) == Some(&path) => {
                    self.queue.select(slot);
                    self.record_slot("queue-start");
                }
                _ => {}
            }
            if replace {
                self.route_work.queue_changed();
                self.browser.queue_changed();
            }
        }
        let opened = (!self.disc && self.browser.remember).then_some(path);
        if !replace && opened.is_none() {
            return;
        }
        if let Some(root) = self.options.profile.clone() {
            let start = Instant::now();
            let job = Update {
                root,
                opened,
                queue: replace.then(|| self.queue.to_vec()),
            };
            if !self.profile_writer.submit(job) {
                self.profile_warning();
            }
            self.wake.notify();
            if self.options.trace.is_some() {
                self.options.record(&format!(
                    "profile submit_us={} replace={replace}",
                    start.elapsed().as_micros()
                ));
            }
        } else if let Some(path) = opened {
            self.push_recent(path);
        }
    }

    fn profile_warning(&mut self) {
        self.error = Some(self.reports.issue(
            "library", "MediaApp::profile_warning",
            "Playback continues. Could not save the queue or recent items. Check profile access and try again.",
        ));
    }

    pub(super) fn drain_profile(&mut self, wait: bool) -> bool {
        let mut success = true;
        while self.profile_writer.outstanding != 0 {
            let Some(receiver) = &self.profile_writer.results else {
                return false;
            };
            let result = if wait {
                receiver.recv().ok()
            } else {
                match receiver.try_recv() {
                    Err(mpsc::TryRecvError::Empty) => break,
                    other => other.ok(),
                }
            };
            let Some(event) = result else {
                self.profile_writer.outstanding = 0;
                self.profile_warning();
                return false;
            };
            self.profile_writer.outstanding -= 1;
            if self.options.trace.is_some() {
                self.options.record(&format!(
                    "profile saved={} elapsed_us={}",
                    event.outcome.is_some(),
                    event.elapsed.as_micros()
                ));
            }
            match event.outcome {
                Some(true) if self.browser.remember => {
                    if let Some(path) = event.opened {
                        self.push_recent(path);
                    }
                }
                Some(_) => {}
                None => {
                    self.profile_warning();
                    success = false;
                }
            }
        }
        success
    }

    pub(super) fn profile_pending(&self) -> usize {
        self.profile_writer.outstanding
    }

    pub(crate) fn flush_profile(&mut self) -> bool {
        self.drain_profile(true)
    }
}

#[cfg(test)]
mod profile_tests {
    use super::*;
    use media_player_client::{Player, library::Source};
    use std::{
        env, fs,
        sync::atomic::{AtomicU64, Ordering},
    };

    fn test_profile_dir(tag: &str) -> PathBuf {
        static SEQ: AtomicU64 = AtomicU64::new(0);
        let id = SEQ.fetch_add(1, Ordering::Relaxed);
        let base = env::var_os("MEDIA_PLAYER_TEST_ROOT")
            .map(PathBuf::from)
            .unwrap_or_else(env::temp_dir);
        let dir = base.join(format!("profile-r02-{tag}-{}-{id}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn single_combined_atomic_snapshot_commits_queue_and_recent_together() {
        let root = test_profile_dir("atomic");
        let item_a = root.join("clip_a.mp4");
        let item_b = root.join("clip_b.mp4");
        fs::write(&item_a, b"a").unwrap();
        fs::write(&item_b, b"b").unwrap();

        let mut writer = Writer::default();
        assert!(writer.submit(Update {
            root: root.clone(),
            opened: Some(item_a.clone()),
            queue: Some(vec![item_a.clone(), item_b.clone()]),
        }));
        assert_eq!(writer.outstanding, 1);

        let event = writer.results.as_ref().unwrap().recv().unwrap();
        assert_eq!(event.outcome, Some(true));
        assert_eq!(event.opened.as_deref(), Some(item_a.as_path()));

        // Both queue and recent history landed together in one combined atomic write.
        let saved_queue = library::list(&root, Source::Queue).unwrap();
        assert_eq!(saved_queue, vec![item_a.clone(), item_b.clone()]);
        let saved_recent = Player::recent_media(&root, None);
        assert_eq!(saved_recent.first(), Some(&item_a));

        // Verify no orphaned temporary files remain after atomic rename.
        let userdata = root.join("userdata");
        let leftover_temps = fs::read_dir(&userdata)
            .unwrap()
            .filter_map(|e| e.ok())
            .filter(|e| e.file_name().to_string_lossy().ends_with(".tmp"))
            .count();
        assert_eq!(leftover_temps, 0);
        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn generation_and_revision_guards_supersede_stale_openings() {
        // Exact generation + revision commits both recent and queue.
        assert_eq!(evaluate_opening_guards(7, 7, 3, 3), (true, true));
        // Stale generation (source changed while opening) blocks everything.
        assert_eq!(evaluate_opening_guards(6, 7, 3, 3), (false, false));
        // Matching generation after user edited queue preserves newer queue revision.
        assert_eq!(evaluate_opening_guards(7, 7, 3, 4), (true, false));
    }

    #[test]
    fn interrupted_write_recovery_preserves_saved_profile_and_handles_blocked_root() {
        let root = test_profile_dir("recovery");
        let first = root.join("first.mp4");
        let second = root.join("second.mp4");
        fs::write(&first, b"1").unwrap();
        fs::write(&second, b"2").unwrap();

        // Commit initial valid snapshot.
        let mut writer = Writer::default();
        assert!(writer.submit(Update {
            root: root.clone(),
            opened: Some(first.clone()),
            queue: Some(vec![first.clone()]),
        }));
        assert_eq!(writer.results.as_ref().unwrap().recv().unwrap().outcome, Some(true));

        // Simulate interrupted previous write leaving orphaned .tmp artifacts behind.
        let userdata = root.join("userdata");
        fs::write(userdata.join("queue.m3u8.99999.tmp"), b"corrupted partial").unwrap();
        fs::write(userdata.join("recent.txt.99999.tmp"), b"corrupted partial").unwrap();

        // Saved profile remains intact and readable despite orphaned temp files.
        assert_eq!(library::list(&root, Source::Queue).unwrap(), vec![first.clone()]);

        // Subsequent commit recovers cleanly and supersedes with the new snapshot.
        assert!(writer.submit(Update {
            root: root.clone(),
            opened: Some(second.clone()),
            queue: Some(vec![first.clone(), second.clone()]),
        }));
        assert_eq!(writer.results.as_ref().unwrap().recv().unwrap().outcome, Some(true));
        assert_eq!(
            library::list(&root, Source::Queue).unwrap(),
            vec![first.clone(), second.clone()]
        );

        // Blocked profile path (regular file occupying profile root) fails gracefully
        // with outcome == None without panicking.
        let blocked = root.join("occupied-file");
        fs::write(&blocked, b"not-a-dir").unwrap();
        assert!(writer.submit(Update {
            root: blocked.clone(),
            opened: Some(second.clone()),
            queue: Some(vec![second]),
        }));
        let failed = writer.results.as_ref().unwrap().recv().unwrap();
        assert_eq!(failed.outcome, None);
        assert_eq!(fs::read(&blocked).unwrap(), b"not-a-dir");
        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn writer_submit_dispatches_asynchronously_without_blocking_caller() {
        let root = test_profile_dir("async");
        let item = root.join("track.mp3");
        fs::write(&item, b"mp3").unwrap();

        let mut writer = Writer::default();
        // Warm worker spawn once, then measure subsequent async enqueue latency.
        assert!(writer.submit(Update {
            root: root.clone(),
            opened: Some(item.clone()),
            queue: Some(vec![item.clone()]),
        }));
        let _ = writer.results.as_ref().unwrap().recv().unwrap();

        let started = Instant::now();
        for _ in 0..4 {
            assert!(writer.submit(Update {
                root: root.clone(),
                opened: Some(item.clone()),
                queue: Some(vec![item.clone()]),
            }));
        }
        // Submitting 4 snapshots enqueues onto the sync_channel without blocking for disk sync.
        let enqueue_elapsed = started.elapsed();
        assert!(enqueue_elapsed < Duration::from_millis(200));
        assert_eq!(writer.outstanding, 5);
        for _ in 0..4 {
            assert_eq!(writer.results.as_ref().unwrap().recv().unwrap().outcome, Some(true));
        }
        let _ = fs::remove_dir_all(&root);
    }
}

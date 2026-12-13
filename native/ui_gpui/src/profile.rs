//! Record an opening only after the same generation starts playback.
//! The disk writer owns no UI state. A queue edit or a privacy toggle
//! crosses a barrier so an older automatic save cannot undo it.
use super::*;
use std::sync::mpsc::{self, Receiver, SyncSender};
use std::thread::{self, JoinHandle};

pub(super) struct Opening {
    pub generation: u64,
    pub queue: OpenQueue,
    pub revision: u64,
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
        if generation != open.generation {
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
        if self.browser.queue_revision() == open.revision {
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

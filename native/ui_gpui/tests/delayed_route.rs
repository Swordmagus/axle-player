//! Standalone Windows regression. Compile with rustc --edition=2024 --test.
//! Use a real blocked reader, then deliver stale callbacks to the shipped
//! scheduler. No player, graphics device, network or installed preferences.
#![cfg(windows)]
#[path = "../src/source_route/pending.rs"]
mod pending;

use pending::{BUDGET, Pending, observation_in_time};
use std::{
    io::{Read, Write, pipe},
    sync::mpsc,
    thread,
    time::{Duration, Instant},
};

#[test]
fn delayed_reader_cannot_publish_or_release_the_new_owner() {
    for release_before_c_deadline in [true, false] {
        let mut requests = Pending::default();
        let a = requests.replace('A');
        assert!(requests.claim_worker(a));
        let (mut receiver, mut sender) = pipe().unwrap();
        let (tx, rx) = mpsc::channel();
        let old = thread::spawn(move || {
            let mut evidence = [0u8; 1];
            tx.send(Instant::now()).unwrap();
            receiver.read_exact(&mut evidence).unwrap();
            (a, evidence[0] as char)
        });
        let start = rx.recv_timeout(Duration::from_secs(2)).unwrap();
        thread::sleep(BUDGET + Duration::from_millis(20));
        assert!(!observation_in_time(start.elapsed()));
        assert!(!old.is_finished());
        let b = requests.replace('B');
        assert!(!requests.claim_worker(b));
        let c_started = Instant::now();
        let c = requests.replace('C');
        assert!(!requests.claim_worker(c));
        assert_eq!(requests.get().map(|(id, _)| id), Some(c));
        assert!(requests.finish(b).is_none());
        let mut published = Vec::new();
        if !release_before_c_deadline {
            thread::sleep(BUDGET + Duration::from_millis(10));
            assert!(!observation_in_time(c_started.elapsed()));
            assert!(!old.is_finished());
            published.push((requests.finish(c).unwrap(), "deadline while reader busy"));
        }
        // Releasing the OS read does not publish A or grant a second slot.
        sender.write_all(b"A").unwrap();
        assert_eq!(old.join().unwrap(), (a, 'A'));
        assert!(!requests.claim_worker(c));
        requests.release_worker(a);
        assert!(requests.finish(a).is_none());
        if release_before_c_deadline {
            assert!(observation_in_time(c_started.elapsed()));
            assert!(requests.claim_worker(c));
            requests.release_worker(a);
            assert!(!requests.claim_worker(c));
            requests.release_worker(c);
            published.push((requests.finish(c).unwrap(), "latest metadata"));
        }
        assert_eq!(published.len(), 1);
        assert_eq!(published[0].0, 'C');
        assert!(requests.finish(c).is_none());
        assert!(requests.get().is_none());
        let next = requests.replace('D');
        assert!(requests.claim_worker(next));
        println!(
            "A stale after {:?}, B superseded, C {}, D admitted",
            start.elapsed(), published[0].1
        );
    }
}

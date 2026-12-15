//! Local, bounded diagnostic reports. The UI never opens or writes a report file.
use serde_json::{Value, json};
use std::collections::VecDeque;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Condvar, Mutex, Once, OnceLock, Weak, mpsc};
use std::thread;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const CHECK_MS: u64 = 10_000;
const CAPACITY: usize = 128;
const RECENT: usize = 20;
const SLOTS: usize = 8;
const SLOT_BYTES: u64 = 256 * 1024;
const MAX_LINE: usize = 4096;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Severity { Info, Warning, Error }
impl Severity {
    pub fn as_str(self) -> &'static str {
        match self { Self::Info => "info", Self::Warning => "warning", Self::Error => "error" }
    }
}
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ContextInfo {
    pub engine: Option<&'static str>,
    pub route: Option<&'static str>,
    pub generation: Option<u64>,
    pub window_mode: Option<&'static str>,
}
#[derive(Clone, Copy)]
pub struct NativeStamp {
    pub sequence: u64,
    /// None for an overwrite notice observed by the reader. The lost events have no known timestamps.
    pub age_ms: Option<u64>,
    pub context: ContextInfo,
    pub code_domain: Option<&'static str>,
}
#[derive(Clone, Debug)]
pub struct Entry {
    pub session: String,
    pub sequence: u64,
    pub utc: String,
    pub unix_ms: u64,
    pub elapsed_ms: u64,
    pub severity: Severity,
    pub category: String,
    pub event: String,
    pub source: Option<String>,
    pub line: Option<u32>,
    pub function: Option<String>,
    pub detail: String,
    pub cause: Option<String>,
    pub evidence: Option<i64>,
    pub source_build: Option<String>,
    pub engine: Option<String>,
    pub route: Option<String>,
    pub generation: Option<u64>,
    pub window_mode: Option<String>,
    pub related_session: Option<String>,
    pub origin: Option<String>,
    pub column: Option<u32>,
    pub compiler_code: Option<String>,
    pub received_unix_ms: u64,
    pub native_sequence: Option<u64>,
    pub native_age_ms: Option<u64>,
    pub code_domain: Option<String>,
    pub incident_id: Option<String>,
}
#[derive(Clone, Debug, Default)]
pub struct JournalStatus {
    pub session: String,
    pub directory: Option<PathBuf>,
    pub latest: Option<PathBuf>,
    pub records: u64,
    pub dropped: u64,
    pub suppressed: u64,
    pub last_check_unix_ms: Option<u64>,
    pub last_check_utc: Option<String>,
    pub last_write_unix_ms: Option<u64>,
    pub write_error: Option<String>,
    pub recent: Vec<Entry>,
}

fn unix_ms() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_millis() as u64
}
fn iso_utc(ms: u64) -> String {
    // Civil date from Unix days, using the 400-year Gregorian cycle.
    let seconds = ms / 1000;
    let days = seconds / 86400 + 719468;
    let era = days / 146097;
    let day = days % 146097;
    let y = (day - day / 1460 + day / 36524 - day / 146096) / 365;
    let ordinal = day - (365 * y + y / 4 - y / 100);
    let m = (5 * ordinal + 2) / 153;
    let d = ordinal - (153 * m + 2) / 5 + 1;
    let month = if m < 10 { m + 3 } else { m - 9 };
    let year = era * 400 + y + u64::from(month <= 2);
    format!("{year:04}-{month:02}-{d:02}T{:02}:{:02}:{:02}.{:03}Z",
        seconds / 3600 % 24, seconds / 60 % 60, seconds % 60, ms % 1000)
}
fn text_field(s: &str, cap: usize) -> String {
    // Product call sites supply static program descriptions. Protect the view
    // when reading malformed or older report text, too.
    if s.contains("://") || s.contains(":\\") || s.contains(":/") || s.contains("\\\\")
        || s.contains("/Users/") || s.contains("/home/") { return "[redacted]".to_owned(); }
    s.chars().filter(|c| !c.is_control()).take(cap).collect()
}
fn id_field(s: &str) -> Option<String> {
    (!s.is_empty() && s.len() <= 96 && s.bytes().all(|c| c.is_ascii_alphanumeric() || b"._:+- ".contains(&c)))
        .then(|| s.to_owned())
}
fn function_field(s: &str) -> Option<String> {
    (!s.is_empty() && s.len() <= 140 &&
        s.bytes().all(|c| c.is_ascii_alphanumeric() || b"_.:~<>,() -".contains(&c))).then(|| s.to_owned())
}
fn source_field(file: &str) -> Option<String> {
    let normalized = file.replace('\\', "/");
    let relative = if let Some(i) = normalized.rfind("/native/") { &normalized[i+1..] }
        else if let Some(i) = normalized.rfind("/crates/gpui_windows/") { &normalized[i+1..] }
        else if normalized.starts_with("native/") || normalized.starts_with("crates/") || normalized.starts_with("src/") {
            &normalized
        } else { normalized.rsplit('/').next()? };
    if relative.is_empty() || relative.len() > 220 || relative.split('/').any(|p| p == ".." || p.is_empty())
        || !relative.bytes().all(|c| c.is_ascii_alphanumeric() || b"_./-".contains(&c)) { return None; }
    Some(relative.to_owned())
}
fn lock<T>(m: &Mutex<T>) -> std::sync::MutexGuard<'_, T> { m.lock().unwrap_or_else(|e| e.into_inner()) }

impl Entry {
    fn bytes(&self) -> io::Result<Vec<u8>> {
        let value = json!({
            "schema":1, "session":self.session, "sequence":self.sequence, "utc":self.utc, "unix_ms":self.unix_ms,
            "elapsed_ms":self.elapsed_ms, "severity":self.severity.as_str(), "category":self.category,
            "event":self.event, "source":self.source, "line":self.line, "function":self.function,
            "detail":self.detail, "cause":self.cause, "evidence":self.evidence, "source_build":self.source_build,
            "engine":self.engine, "route":self.route, "generation":self.generation, "window_mode":self.window_mode,
            "related_session":self.related_session, "origin":self.origin, "column":self.column, "compiler_code":self.compiler_code,
            "received_unix_ms":self.received_unix_ms, "native_sequence":self.native_sequence,
            "native_age_ms":self.native_age_ms, "code_domain":self.code_domain,
            "incident_id":self.incident_id
        });
        let mut data = serde_json::to_vec(&value)?;
        data.push(b'\n');
        if data.len() > MAX_LINE { return Err(io::Error::other("diagnostic entry exceeds its limit")); }
        Ok(data)
    }
    fn parse(bytes: &[u8]) -> Option<Self> {
        if bytes.len() > 8192 { return None; }
        let v: Value = serde_json::from_slice(bytes).ok()?;
        if v.get("schema")?.as_u64()? != 1 { return None; }
        let string = |key: &str| v.get(key).and_then(Value::as_str);
        let unix_ms = v.get("unix_ms")?.as_u64()?;
        let severity = match string("severity")? { "info" => Severity::Info, "warning" => Severity::Warning,
            "error" => Severity::Error, _ => return None };
        Some(Self { session:id_field(string("session")?)?, sequence:v.get("sequence")?.as_u64()?,
            utc:iso_utc(unix_ms), unix_ms, elapsed_ms:v.get("elapsed_ms")?.as_u64()?, severity,
            event:id_field(string("event")?)?, category:id_field(string("category")?)?,
            source:string("source").and_then(source_field),
            line:v.get("line").and_then(Value::as_u64).and_then(|n| u32::try_from(n).ok()),
            function:string("function").and_then(function_field), detail:text_field(string("detail")?, 240),
            cause:string("cause").map(|s| text_field(s, 180)), evidence:v.get("evidence").and_then(Value::as_i64),
            source_build:string("source_build").and_then(id_field), engine:string("engine").and_then(id_field),
            route:string("route").and_then(id_field), window_mode:string("window_mode").and_then(id_field),
            generation:v.get("generation").and_then(Value::as_u64), related_session:string("related_session").and_then(id_field),
            origin:string("origin").and_then(id_field), column:v.get("column").and_then(Value::as_u64).and_then(|n| u32::try_from(n).ok()),
            compiler_code:string("compiler_code").and_then(id_field), received_unix_ms:v.get("received_unix_ms").and_then(Value::as_u64).unwrap_or(unix_ms),
            native_sequence:v.get("native_sequence").and_then(Value::as_u64),
            incident_id:string("incident_id").and_then(id_field),
            native_age_ms:v.get("native_age_ms").and_then(Value::as_u64), code_domain:string("code_domain").and_then(id_field) })
    }
}
fn remember(list: &mut Vec<Entry>, entry: Entry) {
    if entry.category == "journal" && entry.event == "heartbeat" { return; }
    if list.iter().any(|e| e.session == entry.session && e.sequence == entry.sequence) { return; }
    let at = list.partition_point(|other| (other.unix_ms, &other.session, other.sequence)
        <= (entry.unix_ms, &entry.session, entry.sequence));
    list.insert(at, entry);
    if list.len() > RECENT { list.remove(0); }
}

#[derive(Clone, PartialEq, Eq)]
pub struct Observation {
    severity: Severity,
    category: &'static str,
    event: &'static str,
    function: Option<String>,
    detail: &'static str,
    cause: Option<&'static str>,
    evidence: Option<i64>,
    source: Option<String>,
    line: Option<u32>,
    opening: Option<Opening>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
struct Opening {
    generation: Option<u64>,
    native: Option<(u64, &'static str)>,
}

fn native_incident(session: &str, generation: u64, sequence: u64) -> String {
    format!("{session}-g{generation}-n{sequence}")
}

// The journal stays in receipt order. The view groups only explicitly linked
// records, at their earliest occurrence, with all supporting rows preserved.
pub fn incidents(entries: &[Entry]) -> Vec<Vec<&Entry>> {
    let mut groups: Vec<Vec<&Entry>> = Vec::new();
    for entry in entries {
        if let Some(id) = &entry.incident_id
            && let Some(group) = groups.iter_mut().find(|g| {
                g[0].session == entry.session && g[0].generation == entry.generation
                    && g[0].incident_id.as_ref() == Some(id)
            })
        {
            group.push(entry);
        } else {
            groups.push(vec![entry]);
        }
    }
    groups
}

impl Observation {
    #[track_caller]
    pub fn new(severity: Severity, category: &'static str, event: &'static str, function: &str,
               detail: &'static str, cause: Option<&'static str>, evidence: Option<i64>) -> Self {
        let site = std::panic::Location::caller();
        Self { severity, category, event, function:function_field(function), detail, cause, evidence,
            source:source_field(site.file()), line:Some(site.line()), opening:None }
    }
    pub fn at(mut self, file: &str, line: u32) -> Self {
        self.source = source_field(file);
        self.line = (line != 0).then_some(line);
        self
    }
    pub fn opening(mut self, generation: Option<u64>, native: Option<(u64, &'static str)>) -> Self {
        self.opening = Some(Opening { generation, native });
        self
    }
    #[track_caller]
    fn journal(severity: Severity, event: &'static str, detail: &'static str, evidence: Option<i64>) -> Self {
        let site = std::panic::Location::caller();
        Self { severity, category:"journal", event, function:Some("diagnostics::writer".into()), detail,
            cause:None, evidence, source:source_field(site.file()), line:Some(site.line()), opening:None }
    }
}
struct Notice { observation: Observation, at: u64, context: ContextInfo, ack: Option<mpsc::SyncSender<()>>, native: Option<NativeStamp> }
#[derive(Default)]
struct Inbox {
    notices: VecDeque<Notice>,
    conditions: Vec<(Observation, ContextInfo)>,
    native_seen: VecDeque<(u64, Option<u64>, &'static str)>,
    context: ContextInfo,
}
struct Shared {
    start: Instant, start_ms: u64, session: String, build: Option<String>,
    inbox: Mutex<Inbox>, wake: Condvar, status: Mutex<JournalStatus>,
    pulse: AtomicU64, ui_idle: AtomicBool, dropped: AtomicU64, suppressed: AtomicU64, stopping: AtomicBool,
}
impl Shared {
    fn elapsed(&self) -> u64 { self.start.elapsed().as_millis() as u64 }
    fn send(&self, obs: Observation, ack: Option<mpsc::SyncSender<()>>) -> bool {
        self.send_observed(obs, ack, None)
    }
    fn send_observed(&self, obs: Observation, ack: Option<mpsc::SyncSender<()>>, native: Option<NativeStamp>) -> bool {
        if self.stopping.load(Ordering::Acquire) { return false; }
        // No lock used below is held for disk I/O. A contended publisher never
        // waits for a writer or a stalled reporting thread.
        let Ok(mut inbox) = self.inbox.try_lock() else {
            self.dropped.fetch_add(1, Ordering::Relaxed);
            return false;
        };
        if self.stopping.load(Ordering::Acquire) { return false; }
        let mut context = native.map_or(inbox.context, |stamp| stamp.context);
        if let Some(open) = obs.opening {
            // A fast rejection can predate the next periodic UI pulse.
            if context.generation != open.generation || open.generation.is_none() {
                context.route = None;
                context.engine = None;
            }
            context.generation = open.generation;
            if let Some((_, engine)) = open.native { context.engine = Some(engine); }
        }
        let native_key = native.map(|s| (s.sequence, context.generation, obs.event));
        // The source ring has already collapsed unchanged consecutive native
        // faults. A later sequence is a real observation, even at the same site.
        if native_key.is_some_and(|key| inbox.native_seen.contains(&key)) {
            self.suppressed.fetch_add(1, Ordering::Relaxed);
            return true;
        }
        let condition = native.is_none() && obs.opening.is_none() && obs.severity != Severity::Info && ack.is_none();
        if condition && inbox.conditions.iter().any(|(old, ctx)| *old == obs && *ctx == context) {
            self.suppressed.fetch_add(1, Ordering::Relaxed);
            return true;
        }
        if inbox.notices.len() == CAPACITY {
            self.dropped.fetch_add(1, Ordering::Relaxed);
            return false;
        }
        if let Some(key) = native_key {
            if inbox.native_seen.len() == CAPACITY { inbox.native_seen.pop_front(); }
            inbox.native_seen.push_back(key);
        } else if condition {
            // Keep the current observation for this fault site. Changing the
            // code or generation records it immediately, including A -> B -> A.
            inbox.conditions.retain(|(old, _)| !(old.category == obs.category && old.event == obs.event &&
                old.function == obs.function && old.source == obs.source && old.line == obs.line));
            if inbox.conditions.len() == CAPACITY { inbox.conditions.remove(0); }
            inbox.conditions.push((obs.clone(), context));
        }
        inbox.notices.push_back(Notice { observation:obs, at:self.elapsed(), context, ack, native });
        drop(inbox);
        self.wake.notify_one();
        true
    }
    fn entry(&self, seq: u64, at: u64, c: ContextInfo, o: Observation) -> Entry {
        let ms = self.start_ms.saturating_add(at);
        Entry { session:self.session.clone(), sequence:seq, utc:iso_utc(ms), unix_ms:ms, elapsed_ms:at,
            severity:o.severity, category:id_field(o.category).unwrap_or_else(|| "unknown".into()),
            event:id_field(o.event).unwrap_or_else(|| "unknown".into()), source:o.source, line:o.line,
            function:o.function, detail:text_field(o.detail, 240), cause:o.cause.map(|s| text_field(s, 180)),
            evidence:o.evidence, source_build:self.build.clone(), engine:c.engine.and_then(id_field),
            route:c.route.and_then(id_field), generation:c.generation, window_mode:c.window_mode.and_then(id_field),
            related_session:None, origin:Some("runtime".to_owned()), column:None, compiler_code:None,
            received_unix_ms:ms, native_sequence:None, native_age_ms:None, code_domain:None,
            incident_id:o.opening.map(|open| match (open.generation, open.native) {
                (Some(generation), Some((sequence, _))) => native_incident(&self.session, generation, sequence),
                _ => format!("{}-ui{seq}", self.session),
            }) }
    }
}

struct CheckClock { next: u64, last: u64, stalled: bool }
impl CheckClock {
    fn new() -> Self { Self { next:CHECK_MS, last:0, stalled:false } }
    fn check(&mut self, now: u64, pulse: u64) -> Option<(Observation, Option<Observation>)> {
        if now < self.next { return None; }
        let age = now.saturating_sub(pulse);
        let delayed = now.saturating_sub(self.last) > CHECK_MS + CHECK_MS / 2;
        self.last = now;
        self.next = (now / CHECK_MS + 1).saturating_mul(CHECK_MS);
        let evidence = Some(age.min(i64::MAX as u64) as i64);
        let change = if delayed {
            // A suspended machine or a delayed writer also stops this clock.
            // Its samples cannot establish a UI-specific stall.
            Some(Observation::journal(Severity::Info, "watchdog_delayed",
                "The reporting thread missed a check. UI responsiveness during that interval is unknown.", evidence))
        } else if age >= CHECK_MS && !self.stalled {
            self.stalled = true;
            Some(Observation::journal(Severity::Warning, "ui_pulse_overdue",
                "The reporting thread ran on time and observed no UI pulse for at least ten seconds.", evidence))
        } else if age < CHECK_MS && self.stalled {
            self.stalled = false;
            Some(Observation::journal(Severity::Info, "ui_pulse_recovered",
                "A new UI pulse was observed after a missed interval.", evidence))
        } else { None };
        Some((Observation::journal(Severity::Info, "heartbeat",
            "Scheduled report. Evidence is milliseconds since the last UI pulse.", evidence), change))
    }
}

struct Writer {
    shared: Arc<Shared>, store: Option<Store>, pending: VecDeque<Entry>,
    sequence: u64, last_at: u64, retry_after: u64, captured_drops: u64, clock: CheckClock,
    developer_stamps: [Option<(u64, SystemTime)>; 4],
}
impl Writer {
    fn write_pending(&mut self, now: u64, force: bool) {
        let Some(store) = self.store.as_mut() else { return; };
        if !force && now < self.retry_after { return; }
        while let Some(entry) = self.pending.front() {
            let durable = entry.severity != Severity::Info || entry.category == "journal";
            match entry.bytes().and_then(|line| store.append(&line, durable)) {
                Ok(path) => {
                    self.pending.pop_front();
                    let mut status = lock(&self.shared.status);
                    status.latest = Some(path);
                    status.last_write_unix_ms = Some(self.shared.start_ms.saturating_add(now));
                    status.records += 1;
                    status.write_error = None;
                    self.retry_after = 0;
                }
                Err(err) => {
                    let os = err.raw_os_error().map_or(String::new(), |n| format!(" (OS {n})"));
                    // io::Error::to_string can carry an arbitrary path; retain
                    // its actual portable category and numeric OS evidence.
                    lock(&self.shared.status).write_error = Some(format!("Cannot write local reports: {:?}{os}", err.kind()));
                    self.retry_after = now.saturating_add(CHECK_MS);
                    break;
                }
            }
        }
    }
    fn add(&mut self, observed: u64, ctx: ContextInfo, obs: Observation) {
        self.add_observation(observed, ctx, obs, None, None);
    }
    fn add_observation(&mut self, observed: u64, ctx: ContextInfo, obs: Observation, related: Option<String>, native: Option<NativeStamp>) {
        self.sequence += 1;
        self.last_at = self.last_at.max(observed);
        let mut entry = self.shared.entry(self.sequence, self.last_at, ctx, obs);
        entry.related_session = related;
        if let Some(stamp) = native {
            let received = self.shared.start_ms.saturating_add(observed);
            entry.received_unix_ms = received;
            let age = stamp.age_ms.unwrap_or(0);
            entry.unix_ms = received.saturating_sub(age);
            entry.elapsed_ms = observed.saturating_sub(age);
            entry.utc = iso_utc(entry.unix_ms);
            entry.native_sequence = Some(stamp.sequence);
            entry.native_age_ms = stamp.age_ms;
            if stamp.age_ms.is_some() { entry.origin = Some("native".to_owned()); }
            if stamp.age_ms.is_some() && entry.severity == Severity::Error
                && let Some(generation) = entry.generation {
                entry.incident_id = Some(native_incident(&entry.session, generation, stamp.sequence));
            }
            entry.code_domain = stamp.code_domain.and_then(id_field);
        }
        remember(&mut lock(&self.shared.status).recent, entry.clone());
        if self.store.is_none() { return; }
        if self.pending.len() == CAPACITY {
            self.shared.dropped.fetch_add(1, Ordering::Relaxed);
        } else {
            self.pending.push_back(entry);
        }
    }
    fn note_losses(&mut self, now: u64, ctx: ContextInfo) {
        let drops = self.shared.dropped.load(Ordering::Relaxed);
        if drops > self.captured_drops && self.pending.len() < CAPACITY {
            self.add(now, ctx, Observation::journal(Severity::Warning, "events_dropped",
                "The bounded journal discarded submissions. Evidence counts rejected submissions since the preceding notice, including attempts a producer may retry.",
                Some((drops - self.captured_drops).min(i64::MAX as u64) as i64)));
            self.captured_drops = drops;
        }
    }
    fn init_session(shared: &Arc<Shared>, dir: Option<PathBuf>) -> (Self, Ownership) {
        let store = dir.map(|directory| Store { directory, slots:SLOTS, limit:SLOT_BYTES, current:None });
        let mut ownership = Ownership::default();
        let mut prior = Vec::new();
        if let Some(store) = &store && store.prepare().is_ok() {
            ownership.claim(store, &shared.session, &mut prior);
            let history = store.previous(&mut prior);
            lock(&shared.status).recent = history;
        }
        let mut writer = Self { shared:shared.clone(), store, pending:VecDeque::new(), sequence:0, last_at:0,
            retry_after:0, captured_drops:0, clock:CheckClock::new(), developer_stamps:[None; 4] };
        writer.add(0, ContextInfo::default(), Observation::journal(Severity::Info, "session_started",
            "The local diagnostic journal started.", None));
        for previous in prior {
            writer.add_observation(0, ContextInfo::default(), Observation::journal(Severity::Warning, "unclean_previous_session",
                "The previous process has ended. Its exclusive session marker remained active and no orderly-end record was found.",
                Some(i64::from(previous.pid))), Some(previous.session), None);
        }
        writer.write_pending(shared.elapsed(), false);
        writer.developer_rows();
        (writer, ownership)
    }
    fn wait_for_work(&self) -> (VecDeque<Notice>, ContextInfo, bool, u64, u64) {
        let mut inbox = lock(&self.shared.inbox);
        loop {
            let now = self.shared.elapsed();
            if !inbox.notices.is_empty() || self.shared.stopping.load(Ordering::Acquire) || now >= self.clock.next { break; }
            let remaining = Duration::from_millis(self.clock.next - now);
            inbox = self.shared.wake.wait_timeout(inbox, remaining).unwrap_or_else(|e| e.into_inner()).0;
        }
        let now = self.shared.elapsed();
        (std::mem::take(&mut inbox.notices), inbox.context, self.shared.stopping.load(Ordering::Acquire),
         now, self.shared.pulse.load(Ordering::Acquire))
    }
    fn run_watchdog_check(&mut self, now: u64, pulse: u64, ctx: ContextInfo, ownership: &mut Ownership) {
        let effective_pulse = if self.shared.ui_idle.load(Ordering::Acquire) { now } else { pulse };
        let Some((heartbeat, change)) = self.clock.check(now, effective_pulse) else { return; };
        let ms = self.shared.start_ms.saturating_add(now);
        {
            let mut status = lock(&self.shared.status);
            status.last_check_unix_ms = Some(ms);
            status.last_check_utc = Some(iso_utc(ms));
        }
        self.note_losses(now, ctx);
        if let Some(change) = change { self.add(now, ctx, change); }
        self.add(now, ctx, heartbeat);
        self.write_pending(now, false);
        self.recover_deferred_ownership(now, ctx, ownership);
        self.developer_rows();
    }
    fn recover_deferred_ownership(&mut self, now: u64, ctx: ContextInfo, ownership: &mut Ownership) {
        if ownership.lease.is_some() { return; }
        let Some(store) = &self.store else { return; };
        if store.prepare().is_err() { return; }
        let mut missed = Vec::new();
        ownership.claim(store, &self.shared.session, &mut missed);
        if ownership.lease.is_none() { return; }
        let restored = store.previous(&mut missed);
        {
            let mut status = lock(&self.shared.status);
            for entry in restored { remember(&mut status.recent, entry); }
        }
        for p in missed {
            self.add_observation(now, ctx, Observation::journal(Severity::Warning, "unclean_previous_session",
                "The previous process has ended. Its exclusive session marker remained active and no orderly-end record was found.",
                Some(i64::from(p.pid))), Some(p.session), None);
        }
        self.write_pending(now, false);
    }
    fn finish_session(&mut self, now: u64, ctx: ContextInfo, ownership: &mut Ownership) {
        self.write_pending(now, true);
        self.note_losses(now, ctx);
        self.add(now, ctx, Observation::journal(Severity::Info, "session_ended",
            "The player requested an orderly journal shutdown.", None));
        self.write_pending(now, true);
        ownership.finish();
    }
    fn run(shared: Arc<Shared>, dir: Option<PathBuf>) {
        let (mut writer, mut ownership) = Self::init_session(&shared, dir);
        loop {
            let (notices, ctx, stopping, now, pulse) = writer.wait_for_work();
            writer.write_pending(now, false);
            for notice in notices {
                writer.add_observation(notice.at, notice.context, notice.observation, None, notice.native);
                writer.write_pending(now, notice.ack.is_some());
                if let Some(ack) = notice.ack { let _ = ack.try_send(()); }
            }
            writer.run_watchdog_check(now, pulse, ctx, &mut ownership);
            if stopping {
                writer.finish_session(now, ctx, &mut ownership);
                return;
            }
        }
    }
    fn developer_rows(&mut self) {
        let Some(store) = &self.store else { return; };
        let entries = store.developer_since(&mut self.developer_stamps);
        let mut status = lock(&self.shared.status);
        for entry in entries { remember(&mut status.recent, entry); }
    }
}

static NEXT_SESSION: AtomicU64 = AtomicU64::new(1);
static PANIC_JOURNAL: OnceLock<Mutex<Weak<Shared>>> = OnceLock::new();
static PANIC_HOOK: Once = Once::new();

pub struct Journal {
    shared: Arc<Shared>,
    worker: Option<thread::JoinHandle<()>>,
    finished: mpsc::Receiver<()>,
}
impl Journal {
    pub fn start(profile: Option<&Path>, source_build: Option<&str>) -> Self {
        let directory = profile.map(|p| p.join("userdata").join("diagnostics"));
        let start_ms = unix_ms();
        let session = format!("{start_ms:013}-{}-{}", std::process::id(), NEXT_SESSION.fetch_add(1, Ordering::Relaxed));
        let status = JournalStatus { session:session.clone(), directory:directory.clone(),
            write_error:directory.is_none().then(|| "No player profile directory is available.".into()), ..Default::default() };
        let shared = Arc::new(Shared { start:Instant::now(), start_ms, session, build:source_build.and_then(id_field),
            inbox:Mutex::new(Inbox::default()), wake:Condvar::new(), status:Mutex::new(status), pulse:AtomicU64::new(0),
            ui_idle:AtomicBool::new(false), dropped:AtomicU64::new(0), suppressed:AtomicU64::new(0), stopping:AtomicBool::new(false) });
        let (done, finished) = mpsc::sync_channel(1);
        let state = shared.clone();
        let worker = match thread::Builder::new().name("player-diagnostics".into()).spawn(move || {
            Writer::run(state, directory);
            let _ = done.try_send(());
        }) {
            Ok(worker) => Some(worker),
            Err(e) => {
                lock(&shared.status).write_error = Some(format!("Cannot start reporting thread: {:?}", e.kind()));
                None
            }
        };
        Self { shared, worker, finished }
    }
    pub fn pulse(&self, context: ContextInfo) {
        self.shared.ui_idle.store(false, Ordering::Release);
        self.shared.pulse.store(self.shared.elapsed(), Ordering::Release);
        if let Ok(mut inbox) = self.shared.inbox.try_lock() { inbox.context = context; }
    }
    /// Marks the UI event loop as intentionally sleeping at 0 Hz (idle/paused)
    /// so the watchdog does not emit false `ui_pulse_overdue` warnings.
    pub fn set_ui_idle(&self, idle: bool) {
        self.shared.ui_idle.store(idle, Ordering::Release);
        if !idle {
            self.shared.pulse.store(self.shared.elapsed(), Ordering::Release);
        }
    }
    #[track_caller]
    pub fn report(&self, severity: Severity, category: &'static str, event: &'static str, function: &'static str,
                  detail: &'static str, evidence: Option<i64>) -> bool {
        self.record(Observation::new(severity, category, event, function, detail, None, evidence), None)
    }
    pub fn record(&self, observation: Observation, native: Option<NativeStamp>) -> bool {
        self.shared.send_observed(observation, None, native)
    }
    pub fn clear(&self, category: &'static str, event: &'static str) {
        // A recovery must rearm this site even if it coincides with a drain.
        // The critical section only moves bounded in-memory records.
        lock(&self.shared.inbox).conditions.retain(|(o, _)| o.category != category || o.event != event);
    }
    pub fn status(&self) -> JournalStatus {
        let mut s = lock(&self.shared.status).clone();
        s.dropped = self.shared.dropped.load(Ordering::Relaxed);
        s.suppressed = self.shared.suppressed.load(Ordering::Relaxed);
        s
    }
    pub fn install_panic_hook(&self) {
        *lock(PANIC_JOURNAL.get_or_init(|| Mutex::new(Weak::new()))) = Arc::downgrade(&self.shared);
        PANIC_HOOK.call_once(|| {
            let previous = std::panic::take_hook();
            std::panic::set_hook(Box::new(move |panic| {
                if thread::current().name() != Some("player-diagnostics")
                    && let Some(shared) = PANIC_JOURNAL.get().and_then(|m| m.try_lock().ok()?.upgrade()) {
                    let location = panic.location();
                    let observation = Observation { severity:Severity::Error, category:"runtime", event:"panic",
                        function:None, detail:"A Rust panic was observed at this source location.", cause:None, evidence:None,
                        source:location.and_then(|l| source_field(l.file())), line:location.map(|l| l.line()), opening:None };
                    let (done, ack) = mpsc::sync_channel(1);
                    if shared.send(observation, Some(done)) { let _ = ack.recv_timeout(Duration::from_millis(200)); }
                }
                previous(panic);
            }));
        });
    }
    pub fn shutdown(&mut self) -> bool {
        let Some(worker) = self.worker.take() else { return true; };
        {
            let _inbox = lock(&self.shared.inbox);
            self.shared.stopping.store(true, Ordering::Release);
        }
        self.shared.wake.notify_one();
        // A disconnected or failing profile volume must not trap window close.
        // A timed-out writer retains its own state and can finish independently.
        if self.finished.recv_timeout(Duration::from_millis(500)).is_ok() { worker.join().is_ok() } else { false }
    }
}
impl Drop for Journal { fn drop(&mut self) { self.shutdown(); } }

fn regular(meta: &fs::Metadata) -> bool {
    #[cfg(windows)] {
        use std::os::windows::fs::MetadataExt;
        if meta.file_attributes() & 0x400 != 0 { return false; }
    }
    meta.is_file() && !meta.is_symlink()
}
struct Segment { file: File, path: PathBuf, length: u64 }
struct Store { directory: PathBuf, slots: usize, limit: u64, current: Option<Segment> }
fn read_owned(path: &Path, limit: u64) -> io::Result<File> {
    let mut options = OpenOptions::new();
    options.read(true);
    #[cfg(windows)] {
        use std::os::windows::fs::OpenOptionsExt;
        options.custom_flags(0x0020_0000);
    }
    let file = options.open(path)?;
    let m = file.metadata()?;
    if !regular(&m) || m.len() > limit { return Err(io::Error::other("invalid report file")); }
    Ok(file)
}

use media_player_client::process_identity as process;
struct Previous { session: String, pid: u32, birth: u64 }
impl Previous {
    fn parse(data: &[u8]) -> Option<Self> {
        let (session, born) = std::str::from_utf8(data).ok()?.split_once('|')?;
        let mut parts = session.split('-');
        parts.next()?.parse::<u64>().ok()?;
        let pid = parts.next()?.parse::<u32>().ok()?;
        parts.next()?.parse::<u64>().ok()?;
        let birth = born.parse::<u64>().ok()?;
        if parts.next().is_some() || pid == 0 || birth == 0 { return None; }
        Some(Self { session:session.to_owned(), pid, birth })
    }
}
#[derive(Default)]
struct Ownership { lease: Option<File> }
impl Ownership {
    fn claim(&mut self, store: &Store, session: &str, prior: &mut Vec<Previous>) {
        let Some(birth) = process::current() else { return };
        for i in 0..store.slots {
            let path = store.directory.join(format!("owner-{i:02}.marker"));
            if self.lease.is_some() && !fs::symlink_metadata(&path).is_ok_and(|m| regular(&m) && m.len() != 0) {
                continue;
            }
            let mut options = OpenOptions::new();
            options.read(true).write(true).create(self.lease.is_none());
            #[cfg(windows)] {
                use std::os::windows::fs::OpenOptionsExt;
                options.share_mode(1).custom_flags(0x0020_0000);
            }
            let Ok(mut file) = options.open(&path) else { continue };
            if !file.metadata().is_ok_and(|m| regular(&m) && m.len() <= 100) { continue; }
            let mut data = Vec::new();
            if (&mut file).take(101).read_to_end(&mut data).is_err() { continue; }
            let old = if data.is_empty() { None } else {
                let Some(old) = Previous::parse(&data) else { continue };
                if !process::gone(old.pid, old.birth) { continue; }
                Some(old)
            };
            if self.lease.is_none() {
                let marker = format!("{session}|{birth}");
                if file.seek(SeekFrom::Start(0)).and_then(|_| file.write_all(marker.as_bytes()))
                    .and_then(|()| file.set_len(marker.len() as u64)).and_then(|()| file.sync_data()).is_err() { continue; }
                self.lease = Some(file);
            } else if file.set_len(0).and_then(|()| file.sync_data()).is_err() { continue; }
            if let Some(old) = old { prior.push(old); }
        }
    }
    fn finish(&mut self) {
        if let Some(file) = self.lease.take() { let _ = file.set_len(0).and_then(|()| file.sync_data()); }
    }
}
impl Store {
    fn path(&self, i: usize) -> PathBuf { self.directory.join(format!("report-{i:02}.jsonl")) }
    fn prepare(&self) -> io::Result<()> {
        fs::create_dir_all(&self.directory)?;
        self.verify_directory()
    }
    fn verify_directory(&self) -> io::Result<()> {
        let m = fs::symlink_metadata(&self.directory)?;
        #[cfg(windows)] {
            use std::os::windows::fs::MetadataExt;
            if m.file_attributes() & 0x400 != 0 { return Err(io::Error::other("report directory is a reparse point")); }
        }
        if !m.is_dir() || m.is_symlink() { return Err(io::Error::other("report directory is unavailable")); }
        Ok(())
    }
    fn previous(&self, prior: &mut Vec<Previous>) -> Vec<Entry> {
        let mut recent = Vec::new();
        if self.verify_directory().is_err() { return recent; }
        for i in 0..self.slots {
            let path = self.path(i);
            let Ok(file) = read_owned(&path, self.limit) else { continue };
            let mut data = Vec::new();
            if file.take(self.limit).read_to_end(&mut data).is_err() { continue; }
            for row in data.split_inclusive(|&b| b == b'\n') {
                if row.last() == Some(&b'\n') && let Some(entry) = Entry::parse(row) {
                    if entry.category == "journal" && entry.event == "session_ended" {
                        prior.retain(|p| p.session != entry.session);
                    }
                    if entry.category == "journal" && entry.event == "unclean_previous_session" {
                        prior.retain(|p| entry.related_session.as_deref() != Some(p.session.as_str()));
                    }
                    remember(&mut recent, entry);
                }
            }
        }
        recent
    }
    fn developer_since(&self, stamps: &mut [Option<(u64, SystemTime)>; 4]) -> Vec<Entry> {
        const TAIL: u64 = 64 * 1024;
        let mut recent = Vec::new();
        if self.verify_directory().is_err() { return recent; }
        for (i, last) in stamps.iter_mut().enumerate() {
            let path = self.directory.join(format!("source-watch-{i:02}.jsonl"));
            let Ok(mut f) = read_owned(&path, 1024 * 1024) else { *last = None; continue };
            let Ok(meta) = f.metadata() else { continue };
            let stamp = Some((meta.len(), meta.modified().unwrap_or(UNIX_EPOCH)));
            if *last == stamp { continue; }
            let from = meta.len().saturating_sub(TAIL);
            if f.seek(SeekFrom::Start(from.saturating_sub(1))).is_err() { continue; }
            let mut data = Vec::new();
            if f.take(TAIL+1).read_to_end(&mut data).is_err() { continue; }
            *last = stamp;
            let skip = from != 0 && data.first() != Some(&b'\n');
            if from != 0 && data.is_empty() { continue; }
            for row in data[usize::from(from != 0)..].split_inclusive(|&b| b == b'\n').skip(usize::from(skip)) {
                if row.last() == Some(&b'\n') && let Some(entry) = Entry::parse(row)
                    && entry.category == "developer-source" && entry.severity != Severity::Info
                    && matches!(entry.event.as_str(), "diagnostic" | "check_unavailable" | "scan_unavailable" | "build_log_unavailable") {
                    remember(&mut recent, entry);
                }
            }
        }
        recent
    }
    fn acquire(&self, path: &Path, new: bool, replace: bool) -> io::Result<Segment> {
        let mut options = OpenOptions::new();
        options.read(true).write(true).create_new(new);
        #[cfg(windows)] {
            use std::os::windows::fs::OpenOptionsExt;
            // Allow readers. Other processes cannot write, replace or prune the
            // current segment until its owner closes this handle.
            options.share_mode(0x1).custom_flags(0x0020_0000);
        }
        let mut file = options.open(path)?;
        let meta = file.metadata()?;
        if !regular(&meta) { return Err(io::Error::other("invalid report segment")); }
        let mut length = meta.len();
        if replace {
            file.set_len(0)?;
            length = 0;
        } else if length != 0 {
            if length > self.limit { return Err(io::Error::other("report exceeds its limit")); }
            // A process may have died within one write. Never join JSON from
            // the next launch onto an incomplete trailing record.
            let count = length.min(MAX_LINE as u64);
            let mut tail = vec![0; count as usize];
            file.seek(SeekFrom::Start(length-count))?;
            file.read_exact(&mut tail)?;
            if tail.last() != Some(&b'\n') {
                let Some(end) = tail.iter().rposition(|&b| b == b'\n').map(|p| length-count+p as u64+1)
                    .or((count == length).then_some(0)) else { return Err(io::Error::other("unterminated report segment")); };
                file.set_len(end)?;
                length = end;
            }
        }
        file.seek(SeekFrom::End(0))?;
        Ok(Segment { file, path:path.to_owned(), length })
    }
    fn choose(&self, needed: u64) -> io::Result<Segment> {
        self.prepare()?;
        let mut existing = Vec::new();
        let mut missing = Vec::new();
        for i in 0..self.slots {
            let path = self.path(i);
            if self.current.as_ref().is_some_and(|s| s.path == path) { continue; }
            match fs::symlink_metadata(&path) {
                Ok(m) if regular(&m) => existing.push((m.modified().unwrap_or(UNIX_EPOCH), path, m.len())),
                Err(e) if e.kind() == io::ErrorKind::NotFound => missing.push(path),
                _ => {}
            }
        }
        existing.sort_by(|a,b| (a.0, &a.1).cmp(&(b.0, &b.1)));
        let mut err = io::Error::new(io::ErrorKind::WouldBlock, "no writable report segment");
        // A new run appends to its newest available partial segment. Rotation
        // first consumes any empty slots, then replaces the oldest closed one.
        if self.current.is_none() {
            for (_, path, n) in existing.iter().rev() {
                if n.saturating_add(needed) > self.limit { continue; }
                match self.acquire(path, false, false) {
                    Ok(slot) if slot.length + needed <= self.limit => return Ok(slot),
                    Ok(_) => {}, Err(e) => err = e,
                }
            }
        }
        for path in missing {
            match self.acquire(&path, true, false) { Ok(slot) => return Ok(slot), Err(e) => err = e }
        }
        for (_, path, _) in existing {
            match self.acquire(&path, false, true) { Ok(slot) => return Ok(slot), Err(e) => err = e }
        }
        Err(err)
    }
    fn append(&mut self, line: &[u8], durable: bool) -> io::Result<PathBuf> {
        let needed = line.len() as u64;
        if needed > self.limit { return Err(io::Error::other("report line too large")); }
        if self.current.as_ref().is_none_or(|f| f.length + needed > self.limit) {
            match self.choose(needed) {
                Ok(next) => self.current = Some(next),
                // If every other slot belongs to a live writer, recycle only
                // our own full segment. Full simultaneous journals keep moving.
                Err(_) if self.current.is_some() => {
                    if let Some(own) = self.current.as_mut() {
                        own.file.set_len(0)?;
                        own.file.seek(SeekFrom::Start(0))?;
                        own.length = 0;
                    }
                }
                Err(e) => return Err(e),
            }
        }
        let Some(slot) = self.current.as_mut() else {
            return Err(io::Error::other("no active report segment"));
        };
        if let Err(e) = slot.file.write_all(line).and_then(|()| if durable { slot.file.sync_data() } else { Ok(()) }) {
            let _ = slot.file.set_len(slot.length);
            self.current = None;
            return Err(e);
        }
        slot.length += needed;
        Ok(slot.path.clone())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::process::{Command, Stdio};

    struct Temp(PathBuf);
    impl Temp {
        fn new() -> Self {
            let dir = std::env::temp_dir().join(format!("media-journal-test-{}-{}-{}",
                std::process::id(), unix_ms(), NEXT_SESSION.fetch_add(1, Ordering::Relaxed)));
            fs::create_dir(&dir).unwrap();
            Self(dir)
        }
    }
    impl Drop for Temp { fn drop(&mut self) { let _ = fs::remove_dir_all(&self.0); } }
    fn wait(mut condition: impl FnMut() -> bool) {
        let limit = Instant::now() + Duration::from_secs(4);
        while !condition() {
            assert!(Instant::now() < limit, "timed out waiting for diagnostic evidence");
            thread::sleep(Duration::from_millis(8));
        }
    }
    fn data(dir: &Path) -> Vec<Entry> {
        let mut entries = Vec::new();
        for i in 0..SLOTS {
            if let Ok(contents) = fs::read(dir.join(format!("report-{i:02}.jsonl"))) {
                for line in contents.split(|&b| b == b'\n').filter(|s| !s.is_empty()) {
                    entries.push(Entry::parse(line).expect("every stored row is complete JSON"));
                }
            }
        }
        entries
    }
    fn shared() -> Shared {
        Shared { start:Instant::now(), start_ms:0, session:"0000000000000-1-1".into(), build:None,
            inbox:Mutex::new(Inbox::default()), wake:Condvar::new(), status:Mutex::new(JournalStatus::default()),
            pulse:AtomicU64::new(0), ui_idle:AtomicBool::new(false), dropped:AtomicU64::new(0), suppressed:AtomicU64::new(0), stopping:AtomicBool::new(false) }
    }
    #[test]
    fn monotonic_checks_and_stall_recovery() {
        assert_eq!(iso_utc(0), "1970-01-01T00:00:00.000Z");
        assert_eq!(iso_utc(951_782_400_123), "2000-02-29T00:00:00.123Z");
        let mut c = CheckClock::new();
        assert!(c.check(9999, 9990).is_none());
        let (heartbeat, transition) = c.check(10000, 9990).unwrap();
        assert_eq!(heartbeat.severity, Severity::Info);
        assert!(transition.is_none());
        assert_eq!(c.check(20000, 9990).unwrap().1.unwrap().event, "ui_pulse_overdue");
        assert!(c.check(30000, 9990).unwrap().1.is_none());
        assert_eq!(c.check(40000, 39000).unwrap().1.unwrap().event, "ui_pulse_recovered");
        assert_eq!(c.check(70000, 39000).unwrap().1.unwrap().event, "watchdog_delayed");
        assert!(c.check(79999, 39000).is_none());
    }
    #[test]
    fn queue_bounds_and_change_detection() {
        let state = shared();
        let error = Observation::journal(Severity::Error,"decoder","Decoder refused the operation.",Some(-1));
        assert!(state.send(error.clone(), None));
        assert!(state.send(error.clone(), None));
        assert_eq!(state.suppressed.load(Ordering::Relaxed), 1);
        let mut different = error.clone(); different.evidence = Some(-2);
        assert!(state.send(different, None));
        assert!(state.send(error, None));
        assert_eq!(lock(&state.inbox).notices.len(), 3);
        for _ in 3..CAPACITY { assert!(state.send(Observation::journal(Severity::Info,"open","Opened.",None),None)); }
        assert!(!state.send(Observation::journal(Severity::Info,"full","Full.",None),None));
        assert_eq!(state.dropped.load(Ordering::Relaxed), 1);
        let guard = lock(&state.inbox);
        assert!(!state.send(Observation::journal(Severity::Error,"busy","Busy.",None),None));
        assert_eq!(state.dropped.load(Ordering::Relaxed), 2);
        drop(guard);
        let state = Arc::new(state);
        let mut writer = Writer { shared:state.clone(), store:None, pending:VecDeque::new(), sequence:0,
            last_at:0, retry_after:0, captured_drops:0, clock:CheckClock::new(), developer_stamps:[None;4] };
        writer.note_losses(10000, ContextInfo::default());
        writer.note_losses(20000, ContextInfo::default());
        assert_eq!(lock(&state.status).recent.len(), 1);
        assert_eq!(lock(&state.status).recent[0].evidence, Some(2));
    }
    #[test]
    fn late_native_time_order_and_independent_gaps() {
        let state = Arc::new(Shared { start_ms: 100_000, ..shared() });
        let mut writer = Writer { shared:state.clone(), store:None, pending:VecDeque::new(), sequence:0,
            last_at:0, retry_after:0, captured_drops:0, clock:CheckClock::new(), developer_stamps:[None;4] };
        let context = ContextInfo { engine:Some("vlc"), generation:Some(4), ..Default::default() };
        let native = |sequence| NativeStamp { sequence, age_ms:Some(25_000), context, code_domain:Some("hresult") };
        let gap = |sequence| NativeStamp { sequence, age_ms:None, context:ContextInfo::default(), code_domain:None };
        let fault = Observation::journal(Severity::Error, "graph-open", "The graph reported an error.", Some(7));
        let missing = Observation::journal(Severity::Warning, "records_overwritten", "Earlier records were overwritten.", Some(3));
        writer.add(1_000, ContextInfo::default(), Observation::journal(Severity::Info, "ui", "User input.", None));
        for seq in [7, 11] {
            // A retried gap is one observation. A second equal-sized gap is another.
            for _ in 0..2 { assert!(state.send_observed(missing.clone(), None, Some(gap(seq)))); }
            for _ in 0..2 { assert!(state.send_observed(fault.clone(), None, Some(native(seq)))); }
        }
        let notices = std::mem::take(&mut lock(&state.inbox).notices);
        assert_eq!(notices.len(), 4);
        assert_eq!(state.suppressed.load(Ordering::Relaxed), 4);
        for (i, n) in notices.into_iter().enumerate() {
            writer.add_observation(10_000 + i as u64, n.context, n.observation, None, n.native);
        }
        let status = lock(&state.status);
        // Occurrence order includes faults predating this session. Writer sequence retains receipt order.
        assert_eq!(status.recent.iter().map(|e| e.sequence).collect::<Vec<_>>(), [3, 5, 1, 2, 4]);
        let e = Entry::parse(&status.recent[0].bytes().unwrap()).unwrap();
        assert_eq!((e.unix_ms, e.received_unix_ms, e.elapsed_ms), (85_001, 110_001, 0));
        assert_eq!(e.utc, "1970-01-01T00:01:25.001Z");
        assert_eq!((e.native_sequence, e.native_age_ms, e.generation), (Some(7), Some(25_000), Some(4)));
        assert_eq!((e.origin.as_deref(), e.code_domain.as_deref(), e.cause), (Some("native"), Some("hresult"), None));
        let gap = &status.recent[3];
        assert_eq!((gap.native_sequence, gap.native_age_ms, gap.generation, gap.evidence), (Some(7), None, None, Some(3)));
        assert_eq!((gap.unix_ms, gap.received_unix_ms, gap.origin.as_deref()), (110_000, 110_000, Some("runtime")));
    }
    #[test]
    fn opening_incidents_pair_exact_native_origins_and_preserve_retries() {
        let shared = Arc::new(shared());
        lock(&shared.inbox).context = ContextInfo {
            generation: Some(9), route: Some("stale"), engine: Some("vlc"), ..Default::default()
        };
        let mut writer = Writer { shared:shared.clone(), store:None, pending:VecDeque::new(), sequence:0,
            last_at:0, retry_after:0, captured_drops:0, clock:CheckClock::new(), developer_stamps:[None;4] };
        let opening = |generation, native| Observation::new(Severity::Error, "routing", "operation_failed",
            "MediaApp::observe_opening_route", "The opening failed.", None, None).opening(generation, native);
        for (generation, sequence) in [(10, 2), (11, 3), (11, 4)] {
            let context = ContextInfo { engine:Some("directshow"), generation:Some(generation), ..Default::default() };
            let stamp = NativeStamp { sequence, context, age_ms:Some(1), code_domain:Some("hresult") };
            let native = Observation::new(Severity::Error, "native playback", "source-rejected",
                "open", "The engine rejected the source.", None, Some(0x80004005))
                .at("native/src/directshow_backend.cpp", 362);
            let ui = opening(Some(generation), Some((sequence, "directshow")));
            // The helper can receive the native record before or after the UI.
            if sequence == 3 { assert!(shared.send(ui.clone(), None)); }
            assert!(shared.send_observed(native, None, Some(stamp)));
            if sequence != 3 { assert!(shared.send(ui, None)); }
        }
        // Two pre-admission rejections have no native sequence. Neither may
        // acquire the previous generation or disappear as a duplicate.
        for _ in 0..2 { assert!(shared.send(opening(None, None), None)); }
        let notices = std::mem::take(&mut lock(&shared.inbox).notices);
        assert_eq!(notices.len(), 8);
        for (i, n) in notices.into_iter().enumerate() {
            writer.add_observation(100 + 2*i as u64, n.context, n.observation, None, n.native);
        }
        let entries: Vec<_> = lock(&shared.status).recent.iter()
            .map(|row| Entry::parse(&row.bytes().unwrap()).unwrap()).collect();
        assert_eq!(entries.iter().map(|e| e.sequence).collect::<Vec<_>>(), (1..=8).collect::<Vec<_>>());
        let groups = incidents(&entries);
        assert_eq!(groups.iter().map(Vec::len).collect::<Vec<_>>(), [2,2,2,1,1]);
        for pair in &groups[..3] {
            assert!(pair.iter().all(|e| e.engine.as_deref() == Some("directshow") && e.route.is_none()));
            let native = pair.iter().find(|e| e.native_sequence.is_some()).unwrap();
            assert_eq!((native.evidence, native.line), (Some(0x80004005), Some(362)));
        }
        assert!(entries[6..].iter().all(|e| e.generation.is_none()));
        assert_eq!(shared.suppressed.load(Ordering::Relaxed), 0);
        let mut legacy: Value = serde_json::from_slice(&entries[0].bytes().unwrap()).unwrap();
        legacy.as_object_mut().unwrap().remove("incident_id");
        assert!(Entry::parse(&serde_json::to_vec(&legacy).unwrap()).unwrap().incident_id.is_none());
    }
    #[test]
    fn chronological_context_source_clear_and_disk_history() {
        let tmp = Temp::new();
        let mut j = Journal::start(Some(&tmp.0), Some("abc123"));
        wait(|| j.status().records > 0);
        j.pulse(ContextInfo { engine:Some("vlc"), route:Some("automatic"), generation:Some(51), window_mode:Some("fullscreen") });
        let report = || j.record(Observation::new(Severity::Error, "playback", "seek_failure", "media::Controller::seek",
            "Backend rejected the seek.", None, Some(-42)).at("C:\\private\\work\\native\\src\\playback.cpp", 44), None);
        assert!(report());
        wait(|| j.status().records == 2);
        assert!(report());
        assert_eq!(j.status().suppressed, 1);
        j.clear("playback", "seek_failure");
        assert!(report());
        assert!(j.shutdown());
        let directory = tmp.0.join("userdata/diagnostics");
        let rows = data(&directory);
        assert_eq!(rows.iter().map(|e| e.sequence).collect::<Vec<_>>(), [1, 2, 3, 4]);
        assert!(rows.windows(2).all(|p| p[0].unix_ms <= p[1].unix_ms));
        let e = &rows[1];
        assert_eq!((e.source.as_deref(), e.line, e.function.as_deref()), (Some("native/src/playback.cpp"),Some(44),Some("media::Controller::seek")));
        assert_eq!((e.engine.as_deref(), e.generation, e.cause.as_deref(), e.evidence), (Some("vlc"),Some(51),None,Some(-42)));
        let encoded = String::from_utf8(e.bytes().unwrap()).unwrap();
        assert!(!encoded.contains("private") && encoded.contains("\"cause\":null"));
        assert_eq!(text_field("file:///secret.mkv", 30), "[redacted]");
        let old = e.session.clone();
        let mut reopened = Journal::start(Some(&tmp.0), None);
        wait(|| reopened.status().recent.iter().any(|e| e.session == old && e.event == "seek_failure"));
        assert!(!reopened.status().recent.iter().any(|e| e.event == "unclean_previous_session"));
        assert!(reopened.shutdown());
    }
    #[test]
    fn rotation_and_partial_tail_keep_other_live_handles() {
        let tmp = Temp::new();
        let open = || Store { directory:tmp.0.clone(), slots:2, limit:72, current:None };
        let mut a = open();
        let a_path = a.append(b"{\"live\":true}\n", true).unwrap();
        let saved = fs::read(&a_path).unwrap();
        let mut b = open();
        let b_path = b.append(b"{\"other\":true}\n",true).unwrap();
        assert_ne!(a_path,b_path);
        for _ in 0..100 { b.append(b"{\"rotate\":true}\n",false).unwrap(); }
        assert_eq!(fs::read(a_path).unwrap(),saved);
        assert!(fs::metadata(&b_path).unwrap().len() <= 72);
        assert_eq!(fs::read_dir(&tmp.0).unwrap().count(),2);
        drop(b);
        fs::write(&b_path, b"{\"kept\":true}\n{\"interrupted\":").unwrap();
        let mut b = open();
        b.append(b"{\"new\":true}\n", true).unwrap();
        assert_eq!(fs::read(b_path).unwrap(),b"{\"kept\":true}\n{\"new\":true}\n");
    }
    #[test]
    fn unwritable_directory_surfaces_io_error_and_retains_observation() {
        let tmp = Temp::new();
        fs::write(tmp.0.join("userdata"),b"not a directory").unwrap();
        let mut j = Journal::start(Some(&tmp.0),None);
        assert!(j.report(Severity::Error,"playback","decoder_error","test","Decoder returned a failure.",Some(9)));
        wait(|| j.status().write_error.is_some() && j.status().recent.iter().any(|e| e.event=="decoder_error"));
        assert_eq!(j.status().records,0);
        assert!(!j.status().write_error.unwrap().contains(&tmp.0.to_string_lossy().to_string()));
        fs::remove_file(tmp.0.join("userdata")).unwrap();
        assert!(j.shutdown());
        let rows = data(&tmp.0.join("userdata/diagnostics"));
        assert_eq!(rows.iter().filter(|e|e.event=="decoder_error").count(),1);
        assert_eq!(rows.last().unwrap().event,"session_ended");
    }
    #[test]
    fn merges_only_named_developer_failure_files() {
        let tmp = Temp::new();
        let store = Store { directory:tmp.0.clone(), slots:SLOTS, limit:SLOT_BYTES, current:None };
        let s=shared();
        let mut dev=s.entry(1,11,ContextInfo::default(),Observation::journal(Severity::Warning,"diagnostic","A source check raised a warning.",None));
        dev.category="developer-source".into();
        dev.origin=Some("rustc".into());
        dev.compiler_code=Some("E0308".into());
        fs::write(tmp.0.join("source-watch-00.jsonl"),dev.bytes().unwrap()).unwrap();
        dev.sequence=2;
        fs::write(tmp.0.join("unexpected-source.jsonl"),dev.bytes().unwrap()).unwrap();
        dev.severity=Severity::Info;
        fs::write(tmp.0.join("source-watch-01.jsonl"),dev.bytes().unwrap()).unwrap();
        let mut stamps=[None;4];
        let rows=store.developer_since(&mut stamps);
        assert_eq!(rows.len(),1);
        assert_eq!((rows[0].sequence,rows[0].compiler_code.as_deref()),(1,Some("E0308")));
        assert!(store.developer_since(&mut stamps).is_empty());
    }
    #[test]
    #[ignore = "child of the owner/crash regression"]
    fn owned_test_child() {
        let Some(root) = std::env::var_os("PLAYER_JOURNAL_TEST_CHILD_PROFILE") else { return };
        let root = PathBuf::from(root);
        let j = Journal::start(Some(&root), None);
        j.install_panic_hook();
        wait(|| j.status().records > 0);
        fs::write(root.join("child-ready"), j.status().session).unwrap();
        if std::env::var_os("PLAYER_JOURNAL_TEST_PANIC").is_some() {
            panic!("private fixture panic message must not be journaled");
        }
        thread::sleep(Duration::from_secs(30));
    }
    fn child(root: &Path, panic: bool) -> std::process::Child {
        let mut cmd = Command::new(std::env::current_exe().unwrap());
        // libtest omits the crate name. The remaining module path differs
        // between a standalone diagnostics run and the full GPUI binary.
        let (_, module) = module_path!().split_once("::").expect("test module path");
        cmd.arg("--exact").arg(format!("{module}::owned_test_child")).arg("--ignored")
            .env("PLAYER_JOURNAL_TEST_CHILD_PROFILE",root)
            .stdout(Stdio::null()).stderr(Stdio::null());
        if panic { cmd.env("PLAYER_JOURNAL_TEST_PANIC","1"); }
        cmd.spawn().unwrap()
    }
    #[test]
    fn unclean_session_requires_abandoned_marker_and_ended_pid() {
        let tmp=Temp::new();
        let mut child=child(&tmp.0,false);
        wait(|| tmp.0.join("child-ready").is_file());
        let old=fs::read_to_string(tmp.0.join("child-ready")).unwrap();
        let mut live=Journal::start(Some(&tmp.0),None);
        wait(|| live.status().records>0);
        assert!(!live.status().recent.iter().any(|e| e.event=="unclean_previous_session"));
        live.shutdown();
        child.kill().unwrap();
        child.wait().unwrap();
        let mut recovered=Journal::start(Some(&tmp.0),None);
        wait(|| recovered.status().recent.iter().any(|e|e.event=="unclean_previous_session" &&
            e.related_session.as_deref()==Some(old.as_str()) && e.cause.is_none()));
        recovered.shutdown();
        let mut again=Journal::start(Some(&tmp.0),None);
        wait(|| again.status().records>0);
        again.shutdown();
        assert_eq!(data(&tmp.0.join("userdata/diagnostics")).iter().filter(|e| e.event=="unclean_previous_session").count(),1);
    }
    #[test]
    fn panic_location_is_durable_without_payload() {
        let tmp=Temp::new();
        let mut child=child(&tmp.0,true);
        assert!(!child.wait().unwrap().success());
        let entries=data(&tmp.0.join("userdata/diagnostics"));
        let panic=entries.iter().find(|e|e.event=="panic").unwrap();
        assert!(panic.source.as_deref().is_some_and(|s| s.ends_with("diagnostics.rs")) && panic.line.unwrap()>0);
        assert!(panic.function.is_none() && panic.cause.is_none());
        assert!(!String::from_utf8(panic.bytes().unwrap()).unwrap().contains("private fixture"));
    }
}

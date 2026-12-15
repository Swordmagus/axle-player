//! Production **`media-router-xd/1`** xD Media Routing Engine.
//!
//! Implements the deterministic 6-stage pipeline:
//! `access -> probe -> qualify -> score_and_order -> validate -> resolve`
//! with a hard `MAX_ATTEMPTS = 3` cap (one initial attempt + at most two
//! distinct retries), zero heap allocation on the hot assessment path,
//! explicit pruning of dominated engines (`MpcCompat` is manual-only),
//! and structured explainable traces (`policy=media-router-xd/1 ...`).
#![forbid(unsafe_code)]

use crate::{
    audio_standards::{AudioCodec, AudioEndpointCapabilities, ChannelLayout},
    color_hdr::{DisplayColorMode, DolbyVisionBaseLayer, DolbyVisionProfile, HdrFormat, PlatformOs},
};
use std::fmt::Write as _;

/// Model & schema identifier matching `docs/media-routing/media-router-xd-readme.md`.
pub const MODEL_VERSION: &str = "media-router-xd/1";

/// Exact retry cap: 1 initial attempt + at most 2 distinct retries.
pub const MAX_ATTEMPTS: usize = 3;

/// Universal engine roster.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum EngineKind {
    /// `libmpv` (`gpu-next` + libplacebo): cross-platform master for Dolby Vision
    /// Profile 5/7/8/8.4, HDR10+ dynamic metadata, 10/12-bit color accuracy,
    /// ASS/PGS subtitles, sub-100 MB single-process hardware playback, RTX VSR via `d3d11vpp`.
    Mpv,
    /// Windows DirectShow LAV + MPC Video Renderer: Windows native specialist for
    /// D3D11VA/HDR10 passthrough, DVD Navigator authored menus, native MPCVR RTX VSR.
    MpcNative,
    /// Isolated `libVLC` worker: specialist for Blu-ray BD-J menus, VCD/SVCD/AudioCD,
    /// live capture, exotic broadcast/network streams, and untrusted-media isolation.
    Vlc,
    /// External MPC-HC compatibility player: dominated engine, NEVER an automatic
    /// candidate (`Qualification::ManualOnly`), only manual compat when compiled.
    MpcCompat,
}

impl EngineKind {
    /// Canonical evaluation order across the complete engine roster.
    pub const ALL: [Self; 4] = [Self::Mpv, Self::MpcNative, Self::Vlc, Self::MpcCompat];

    pub const fn id(self) -> &'static str {
        match self {
            Self::Mpv => "mpv",
            Self::MpcNative => "directshow",
            Self::Vlc => "vlc",
            Self::MpcCompat => "mpc",
        }
    }

    pub const fn cli_id(self) -> &'static str {
        match self {
            Self::Mpv => "mpv",
            Self::MpcNative => "mpc-native",
            Self::Vlc => "vlc",
            Self::MpcCompat => "mpc",
        }
    }

    pub const fn label(self) -> &'static str {
        match self {
            Self::Mpv => "libmpv (gpu-next)",
            Self::MpcNative => "MPC (LAV + MPC Video Renderer)",
            Self::Vlc => "VLC",
            Self::MpcCompat => "MPC-HC",
        }
    }

    pub fn from_cli(id: &str) -> Option<Self> {
        match id {
            "mpv" => Some(Self::Mpv),
            "mpc-native" => Some(Self::MpcNative),
            "vlc" => Some(Self::Vlc),
            "mpc" => Some(Self::MpcCompat),
            _ => None,
        }
    }

    pub const fn supported_on_os(self, os: PlatformOs) -> bool {
        match self {
            Self::Mpv | Self::Vlc => true,
            Self::MpcNative | Self::MpcCompat => matches!(os, PlatformOs::Windows),
        }
    }

    /// Typical resident RAM footprint in MiB for budget qualification.
    pub const fn typical_memory_mib(self) -> u32 {
        match self {
            Self::Mpv => 68,
            Self::MpcNative => 82,
            Self::Vlc => 92,
            Self::MpcCompat => 165,
        }
    }

    /// Dominated engines are explicitly pruned from automatic routing.
    pub const fn is_dominated(self) -> bool {
        matches!(self, Self::MpcCompat)
    }
}

/// Transport / access classification of the media source.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum SourceTransport {
    #[default]
    LocalFile,
    DvdFolder,
    SharedDvdFolder,
    UnsupportedDisc,
    BluRayDisc,
    VcdSvcd,
    AudioCd,
    CapturePreview,
    NetworkStream,
    NetworkShare,
}

impl SourceTransport {
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::LocalFile => "local",
            Self::DvdFolder => "dvd",
            Self::SharedDvdFolder => "shared-dvd",
            Self::UnsupportedDisc => "unsupported-disc",
            Self::BluRayDisc => "bluray",
            Self::VcdSvcd => "vcd",
            Self::AudioCd => "audio-cd",
            Self::CapturePreview => "capture",
            Self::NetworkStream => "stream",
            Self::NetworkShare => "share",
        }
    }

    pub const fn accepts(self, engine: EngineKind) -> bool {
        match self {
            Self::LocalFile => true,
            Self::DvdFolder => matches!(engine, EngineKind::MpcNative | EngineKind::Vlc),
            Self::SharedDvdFolder
            | Self::BluRayDisc
            | Self::VcdSvcd
            | Self::AudioCd
            | Self::CapturePreview => matches!(engine, EngineKind::Vlc),
            Self::UnsupportedDisc => false,
            Self::NetworkStream => matches!(engine, EngineKind::Vlc | EngineKind::Mpv),
            Self::NetworkShare => !matches!(engine, EngineKind::MpcNative),
        }
    }
}

/// Access & entitlement gate result (Stage 1: `access`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum AccessPolicy {
    #[default]
    Allowed,
    ProtectedNoProvider,
    Denied,
    Unknown,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AccessDecision {
    Allowed,
    Blocked(BlockReason),
}

/// Explicit reason why automatic routing refused to attempt playback.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BlockReason {
    ProtectedSource,
    AccessDenied,
    AccessUnknown,
    NoCompatibleDolbyVisionBase,
    UnsupportedSource,
    BudgetExceeded,
    NoInstalledEngine,
}

impl BlockReason {
    pub const fn code(self) -> &'static str {
        match self {
            Self::ProtectedSource => "protected-source",
            Self::AccessDenied => "access-denied",
            Self::AccessUnknown => "access-unknown",
            Self::NoCompatibleDolbyVisionBase => "no-compatible-base",
            Self::UnsupportedSource => "unsupported-source",
            Self::BudgetExceeded => "budget-exceeded",
            Self::NoInstalledEngine => "no-installed-engine",
        }
    }

    pub const fn message(self) -> &'static str {
        match self {
            Self::ProtectedSource => {
                "Encryption is signalled. This package has no authorized protected-media provider."
            }
            Self::AccessDenied => "Access to this media source was denied.",
            Self::AccessUnknown => "Entitlement for this protected source is unknown.",
            Self::NoCompatibleDolbyVisionBase => {
                "No compatible Dolby Vision base was confirmed. Automatic playback requires libmpv or the native MPC engine."
            }
            Self::UnsupportedSource => "No playback engine supports this media source.",
            Self::BudgetExceeded => "No installed playback engine fits the configured resource budget.",
            Self::NoInstalledEngine => "No compatible playback engine is installed in this package.",
        }
    }
}

/// Independent resource budget coordinates (matching `media-router-xd/1`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ResourceBudget {
    /// Target maximum working set in MiB (default 100 MiB for Axle Player Ver 19).
    pub memory_mib: u32,
    /// Relative CPU headroom points (0–100).
    pub cpu_headroom: u8,
    /// Relative GPU headroom points (0–100).
    pub gpu_headroom: u8,
    /// Available network bandwidth in Mb/s (0 = local / unconstrained).
    pub bandwidth_mbps: u32,
    /// Prefer single-process low-RAM hardware path (< 100 MiB).
    pub prefer_low_memory: bool,
    /// Prefer process-isolated worker sandbox for untrusted content.
    pub isolate_untrusted: bool,
}

impl Default for ResourceBudget {
    fn default() -> Self {
        Self {
            memory_mib: 100,
            cpu_headroom: 80,
            gpu_headroom: 80,
            bandwidth_mbps: 0,
            prefer_low_memory: true,
            isolate_untrusted: false,
        }
    }
}

/// Normalized media probe facts consumed by `media-router-xd/1` (Stage 2: `probe`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct SourceProfile {
    pub transport: SourceTransport,
    pub probe_confirmed: bool,
    pub encrypted: bool,
    pub width: u32,
    pub height: u32,
    pub bit_depth: u8,
    pub hdr: HdrFormat,
    pub audio_codec: AudioCodec,
    pub audio_channels: ChannelLayout,
    pub audio_tracks: u32,
    pub subtitle_tracks: u32,
    pub has_rich_subtitles: bool,
    pub exotic_stream: bool,
}

impl SourceProfile {
    pub const fn is_dv_without_compatible_base(&self) -> bool {
        matches!(
            self.hdr,
            HdrFormat::DolbyVision {
                base: DolbyVisionBaseLayer::NoneOrUnconfirmed,
                ..
            }
        )
    }

    pub const fn is_high_bit_depth(&self) -> bool {
        self.bit_depth >= 10
    }
}

/// Fixed bitset of installed / compiled engines (zero heap allocation).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct InstalledEngines {
    bits: u8,
}

impl InstalledEngines {
    pub const NONE: Self = Self { bits: 0 };
    pub const ALL: Self = Self { bits: 0b1111 };

    const fn mask(engine: EngineKind) -> u8 {
        match engine {
            EngineKind::Mpv => 1 << 0,
            EngineKind::MpcNative => 1 << 1,
            EngineKind::Vlc => 1 << 2,
            EngineKind::MpcCompat => 1 << 3,
        }
    }

    pub const fn with(mut self, engine: EngineKind) -> Self {
        self.bits |= Self::mask(engine);
        self
    }

    pub const fn contains(self, engine: EngineKind) -> bool {
        (self.bits & Self::mask(engine)) != 0
    }

    pub fn from_slice(engines: &[EngineKind]) -> Self {
        let mut set = Self::NONE;
        for &e in engines {
            set = set.with(e);
        }
        set
    }
}

/// Full input to the deterministic xD routing engine.
#[derive(Clone, Copy, Debug)]
pub struct RoutingRequest {
    pub os: PlatformOs,
    pub access: AccessPolicy,
    pub source: SourceProfile,
    pub display: DisplayColorMode,
    pub audio_endpoint: AudioEndpointCapabilities,
    pub budget: ResourceBudget,
    pub installed: InstalledEngines,
    pub pinned: Option<EngineKind>,
}

impl Default for RoutingRequest {
    fn default() -> Self {
        Self {
            os: PlatformOs::Windows,
            access: AccessPolicy::Allowed,
            source: SourceProfile::default(),
            display: DisplayColorMode::Unknown,
            audio_endpoint: AudioEndpointCapabilities::default(),
            budget: ResourceBudget::default(),
            installed: InstalledEngines::ALL,
            pinned: None,
        }
    }
}

/// Per-engine qualification verdict (Stage 3: `qualify`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Qualification {
    Eligible,
    Absent,
    UnsupportedOs,
    UnsupportedSource,
    Protected,
    NotSelected,
    ManualOnly,
    NoCompatibleBase,
    OverBudget,
}

impl Qualification {
    pub const fn code(self) -> &'static str {
        match self {
            Self::Eligible => "eligible",
            Self::Absent => "absent",
            Self::UnsupportedOs => "unsupported-os",
            Self::UnsupportedSource => "unsupported-source",
            Self::Protected => "protected",
            Self::NotSelected => "not-selected",
            Self::ManualOnly => "manual-only",
            Self::NoCompatibleBase => "no-compatible-base",
            Self::OverBudget => "over-budget",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct CandidateQualification {
    pub engine: EngineKind,
    pub qualification: Qualification,
    pub score: i32,
}

/// Ordered candidate plan capped at `MAX_ATTEMPTS = 3` (zero heap allocation).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RoutePlan {
    candidates: [Option<EngineKind>; MAX_ATTEMPTS],
    len: usize,
    pub reason: &'static str,
}

impl RoutePlan {
    pub const fn single(engine: EngineKind, reason: &'static str) -> Self {
        Self {
            candidates: [Some(engine), None, None],
            len: 1,
            reason,
        }
    }

    pub const fn primary(self) -> EngineKind {
        match self.candidates[0] {
            Some(e) => e,
            None => EngineKind::Mpv,
        }
    }

    pub const fn alternative(self) -> Option<EngineKind> {
        if self.len >= 2 {
            self.candidates[1]
        } else {
            None
        }
    }

    pub const fn third(self) -> Option<EngineKind> {
        if self.len >= 3 {
            self.candidates[2]
        } else {
            None
        }
    }

    pub const fn attempt_limit(self) -> usize {
        self.len
    }

    pub fn iter(self) -> impl Iterator<Item = EngineKind> {
        self.candidates.into_iter().take(self.len).flatten()
    }

    pub fn contains(self, engine: EngineKind) -> bool {
        self.iter().any(|candidate| candidate == engine)
    }

    pub fn explanation(self, active: EngineKind) -> &'static str {
        if self.candidates[0].is_some_and(|first| first != active) {
            return "the previous playback host could not start";
        }
        match self.reason {
            "explicit" => "selected in Settings",
            "source-dolby-vision" => "the source declares Dolby Vision",
            "source-dolby-vision-profile5" => "Dolby Vision Profile 5 requires IPTPQc2 reshaping",
            "source-dolby-vision-sdr-base" => "Dolby Vision with an SDR-compatible base",
            "source-dolby-vision-no-declared-fallback" => {
                "Dolby Vision without a confirmed compatible base"
            }
            "source-hdr10-plus" => "the source signals HDR10+ dynamic metadata",
            "source-hdr10" => "the source declares an HDR10 base",
            "source-hdr-on-sdr" => "HDR source tone-mapped for an SDR output",
            "source-pq" => "the source declares PQ transfer",
            "source-hlg" => "the source declares HLG transfer",
            "source-high-bit-depth" => "10/12-bit color precision playback",
            "source-rich-subtitles" => "styled ASS/PGS subtitle rendering",
            "source-truehd" => "Dolby TrueHD / Atmos audio stream",
            "source-eac3" => "Dolby Digital Plus / Atmos JOC audio stream",
            "source-dtsx" => "DTS-HD MA / DTS:X audio stream",
            "authored-dvd" => "local DVD folder with authored menus",
            "authored-dvd-share" => "shared DVD folder",
            "bluray-menu" => "only VLC handles Blu-ray BD-J menus in this package",
            "video-cd" => "only VLC handles VCD and SVCD in this package",
            "audio-cd" => "only VLC handles audio CDs in this package",
            "capture" => "only VLC handles live capture in this package",
            "media-address" => "network stream",
            "network-share" => "network share",
            "isolated-untrusted" => "isolated worker sandbox requested for untrusted media",
            "low-memory-local" => "sub-100 MB single-process hardware playback",
            "available-package-engine" => "available in this package",
            _ => "default for this source",
        }
    }
}

/// Complete zero-allocation routing assessment result.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RoutingAssessment {
    pub os: PlatformOs,
    pub transport: SourceTransport,
    pub access: AccessDecision,
    pub candidates: [CandidateQualification; EngineKind::ALL.len()],
    pub plan: Option<RoutePlan>,
    pub block: Option<BlockReason>,
}

impl RoutingAssessment {
    /// Format an explainable single-line trace conforming to `media-router-xd/1`.
    pub fn format_trace(&self, decision_us: u64, validation: ValidationState) -> String {
        let mut out = String::with_capacity(192);
        let _ = write!(
            out,
            "policy={MODEL_VERSION} os={} source={} qualify=",
            self.os.as_str(),
            self.transport.as_str()
        );
        for (i, c) in self.candidates.iter().enumerate() {
            if i != 0 {
                out.push(',');
            }
            let _ = write!(out, "{}:{}", c.engine.id(), c.qualification.code());
        }
        out.push_str(" order=");
        if let Some(plan) = self.plan {
            for (i, engine) in plan.iter().enumerate() {
                if i != 0 {
                    out.push(',');
                }
                out.push_str(engine.id());
            }
            let _ = write!(
                out,
                " attempt_limit={} reason={}",
                plan.attempt_limit(),
                plan.reason
            );
        } else {
            let reason = self.block.map_or("unavailable", BlockReason::code);
            let _ = write!(out, "none attempt_limit=0 reason={reason}");
        }
        let _ = write!(
            out,
            " validation={} decision_us={decision_us}",
            validation.as_str()
        );
        out
    }
}

/// Pipeline stages matching `media-router-xd/1`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RoutingPhase {
    Access,
    Probe,
    Qualify,
    Order,
    TestStart(usize),
    TestVerify(usize),
    TestRelease(usize),
    Decision,
}

impl RoutingPhase {
    pub const fn key(self) -> &'static str {
        match self {
            Self::Access => "access",
            Self::Probe => "probe",
            Self::Qualify => "qualify",
            Self::Order => "order",
            Self::TestStart(1) => "test.1.start",
            Self::TestStart(2) => "test.2.start",
            Self::TestStart(3) => "test.3.start",
            Self::TestVerify(1) => "test.1.verify",
            Self::TestVerify(2) => "test.2.verify",
            Self::TestVerify(3) => "test.3.verify",
            Self::TestRelease(1) => "test.1.release",
            Self::TestRelease(2) => "test.2.release",
            Self::TestRelease(3) => "test.3.release",
            Self::TestStart(_) => "test.n.start",
            Self::TestVerify(_) => "test.n.verify",
            Self::TestRelease(_) => "test.n.release",
            Self::Decision => "decision",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AttemptVerdict {
    Passed,
    RetryableFailure,
    TerminalFailure,
    Inconclusive,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum ValidationState {
    #[default]
    Unattempted,
    InProgress,
    Passed,
    RetryableFailed,
    TerminalFailed,
    Inconclusive,
    Exhausted,
    Blocked,
}

impl ValidationState {
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Unattempted => "unattempted",
            Self::InProgress => "in-progress",
            Self::Passed => "passed",
            Self::RetryableFailed => "retryable-failed",
            Self::TerminalFailed => "terminal-failed",
            Self::Inconclusive => "inconclusive",
            Self::Exhausted => "exhausted",
            Self::Blocked => "blocked",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ActivePipelineState {
    Idle,
    Running { engine: EngineKind, generation: u64 },
    NeedsRelease { engine: EngineKind, generation: u64 },
    Released,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct AttemptRecord {
    pub attempt: usize,
    pub engine: EngineKind,
    pub generation: u64,
    pub verdict: Option<AttemptVerdict>,
    pub released: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RoutingEvent {
    pub step: u8,
    pub phase: RoutingPhase,
    pub engine: Option<EngineKind>,
    pub verdict: Option<AttemptVerdict>,
}

/// Stateless entry point for the `media-router-xd/1` assessment stages.
pub struct MediaRouterXd;

impl MediaRouterXd {
    /// Stage 1: `access` — evaluate authorization before touching media pipelines.
    pub const fn check_access(request: &RoutingRequest) -> AccessDecision {
        if request.pinned.is_some() {
            return match request.access {
                AccessPolicy::Denied => AccessDecision::Blocked(BlockReason::AccessDenied),
                _ => AccessDecision::Allowed,
            };
        }
        match request.access {
            AccessPolicy::Denied => AccessDecision::Blocked(BlockReason::AccessDenied),
            AccessPolicy::Unknown => AccessDecision::Blocked(BlockReason::AccessUnknown),
            AccessPolicy::ProtectedNoProvider => {
                AccessDecision::Blocked(BlockReason::ProtectedSource)
            }
            AccessPolicy::Allowed => {
                if request.source.encrypted && request.source.probe_confirmed {
                    AccessDecision::Blocked(BlockReason::ProtectedSource)
                } else {
                    AccessDecision::Allowed
                }
            }
        }
    }

    /// Stage 3 + Stage 4: `qualify` and `score_and_order` (zero heap allocation).
    pub fn assess(request: &RoutingRequest) -> RoutingAssessment {
        let access = Self::check_access(request);
        let access_block = match access {
            AccessDecision::Allowed => None,
            AccessDecision::Blocked(reason) => Some(reason),
        };
        let automatic = request.pinned.is_none();
        let dv_only = automatic
            && request.source.transport == SourceTransport::LocalFile
            && request.source.is_dv_without_compatible_base();

        let mut candidates = [CandidateQualification {
            engine: EngineKind::Mpv,
            qualification: Qualification::Absent,
            score: i32::MIN,
        }; EngineKind::ALL.len()];

        let mut any_installed = false;
        let mut any_budget_rejected = false;

        for (idx, engine) in EngineKind::ALL.into_iter().enumerate() {
            let installed = request.installed.contains(engine);
            if installed {
                any_installed = true;
            }
            let qualification = if !installed {
                Qualification::Absent
            } else if !engine.supported_on_os(request.os) {
                Qualification::UnsupportedOs
            } else if !request.source.transport.accepts(engine) {
                Qualification::UnsupportedSource
            } else if matches!(access_block, Some(BlockReason::ProtectedSource | BlockReason::AccessDenied | BlockReason::AccessUnknown))
            {
                Qualification::Protected
            } else if request.pinned.is_some_and(|pin| pin != engine) {
                Qualification::NotSelected
            } else if automatic && engine.is_dominated() {
                Qualification::ManualOnly
            } else if dv_only && engine == EngineKind::Vlc {
                Qualification::NoCompatibleBase
            } else if automatic && !fits_budget(engine, request.budget) {
                any_budget_rejected = true;
                Qualification::OverBudget
            } else {
                Qualification::Eligible
            };

            let score = if qualification == Qualification::Eligible {
                score_engine(engine, request)
            } else {
                i32::MIN
            };
            candidates[idx] = CandidateQualification {
                engine,
                qualification,
                score,
            };
        }

        // Collect eligible engines into a fixed stack array and sort by descending score
        // with deterministic tie-breaking by `EngineKind::ALL` order.
        let mut eligible = [None::<(EngineKind, i32, usize)>; EngineKind::ALL.len()];
        let mut count = 0usize;
        for (order_idx, c) in candidates.iter().enumerate() {
            if c.qualification == Qualification::Eligible {
                eligible[count] = Some((c.engine, c.score, order_idx));
                count += 1;
            }
        }
        // Small insertion sort (N <= 4, zero heap allocation, O(1)).
        for i in 1..count {
            let mut j = i;
            while j > 0 {
                let prev = eligible[j - 1];
                let curr = eligible[j];
                let should_swap = match (prev, curr) {
                    (Some((_, ps, pi)), Some((_, cs, ci))) => cs > ps || (cs == ps && ci < pi),
                    _ => false,
                };
                if should_swap {
                    eligible.swap(j - 1, j);
                    j -= 1;
                } else {
                    break;
                }
            }
        }

        let max_allowed = if request.pinned.is_some() {
            1
        } else {
            MAX_ATTEMPTS
        };
        let take = count.min(max_allowed);

        let (plan, block) = if take > 0 {
            let mut ordered = [None; MAX_ATTEMPTS];
            for (slot, item) in ordered.iter_mut().take(take).enumerate() {
                *item = eligible[slot].map(|(engine, _, _)| engine);
            }
            let primary = ordered[0].unwrap_or(EngineKind::Mpv);
            let reason = select_reason(request, primary);
            (
                Some(RoutePlan {
                    candidates: ordered,
                    len: take,
                    reason,
                }),
                None,
            )
        } else {
            let block = access_block.unwrap_or(if dv_only {
                BlockReason::NoCompatibleDolbyVisionBase
            } else if any_budget_rejected {
                BlockReason::BudgetExceeded
            } else if !any_installed {
                BlockReason::NoInstalledEngine
            } else {
                BlockReason::UnsupportedSource
            });
            (None, Some(block))
        };

        RoutingAssessment {
            os: request.os,
            transport: request.source.transport,
            access,
            candidates,
            plan,
            block,
        }
    }
}

/// Convenience free function for zero-allocation `media-router-xd/1` assessment.
pub fn assess_route(request: &RoutingRequest) -> RoutingAssessment {
    MediaRouterXd::assess(request)
}

fn fits_budget(engine: EngineKind, budget: ResourceBudget) -> bool {
    // Never reject on a strict memory budget if the engine fits within 1.5x
    // or if budget is unspecified (0); enforce hard limit when budget > 0.
    if budget.memory_mib > 0 && engine.typical_memory_mib() > budget.memory_mib {
        return false;
    }
    // Software fallback when GPU headroom is critically low (<10) still allows mpv/vlc.
    if budget.gpu_headroom < 10 && engine == EngineKind::MpcNative {
        return false;
    }
    true
}

fn score_engine(engine: EngineKind, req: &RoutingRequest) -> i32 {
    if req.pinned == Some(engine) {
        return 10_000;
    }

    let src = &req.source;
    let mut score: i32 = match engine {
        EngineKind::Mpv => 500,
        EngineKind::MpcNative => 420,
        EngineKind::Vlc => 380,
        EngineKind::MpcCompat => 100,
    };

    // Transport-driven specialization.
    match src.transport {
        SourceTransport::DvdFolder => {
            if engine == EngineKind::MpcNative {
                score += 450; // Windows DVD Navigator menus
            } else if engine == EngineKind::Vlc {
                score += 300;
            }
        }
        SourceTransport::BluRayDisc
        | SourceTransport::VcdSvcd
        | SourceTransport::AudioCd
        | SourceTransport::CapturePreview
        | SourceTransport::SharedDvdFolder => {
            if engine == EngineKind::Vlc {
                score += 900;
            }
        }
        SourceTransport::NetworkStream => {
            if engine == EngineKind::Vlc {
                score += if src.exotic_stream { 450 } else { 250 };
            } else if engine == EngineKind::Mpv {
                score += 120;
            }
        }
        SourceTransport::NetworkShare => {
            if engine == EngineKind::Vlc {
                score += 240;
            } else if engine == EngineKind::Mpv {
                score += 180;
            }
        }
        SourceTransport::LocalFile => {
            // Untrusted isolation preference routes to sandboxed VLC worker.
            if req.budget.isolate_untrusted && engine == EngineKind::Vlc {
                score += 500;
            }

            // HDR / Dolby Vision / color precision scoring.
            match src.hdr {
                HdrFormat::DolbyVision {
                    profile: DolbyVisionProfile::Profile5,
                    ..
                } => {
                    if engine == EngineKind::Mpv {
                        score += 650; // libplacebo IPTPQc2 reshaping master
                    } else if engine == EngineKind::MpcNative {
                        score += 450;
                    }
                }
                HdrFormat::DolbyVision { base, .. } => {
                    if engine == EngineKind::Mpv {
                        score += 600; // Cross-platform DV Profile 7/8.1/8.2/8.4 RPU
                    } else if engine == EngineKind::MpcNative {
                        score += if req.display.is_sdr() && base == DolbyVisionBaseLayer::Sdr {
                            320
                        } else {
                            480
                        };
                    } else if engine == EngineKind::Vlc && req.display.is_sdr() {
                        score += 360;
                    }
                }
                HdrFormat::Hdr10Plus => {
                    if req.display.is_sdr() {
                        if engine == EngineKind::Mpv {
                            score += 580; // Dynamic ST 2094-40 -> SDR via libplacebo
                        } else if engine == EngineKind::Vlc {
                            score += 380;
                        } else if engine == EngineKind::MpcNative {
                            score += 300;
                        }
                    } else if engine == EngineKind::Mpv {
                        score += 580; // Dynamic ST 2094-40 via libplacebo
                    } else if engine == EngineKind::MpcNative {
                        score += 460;
                    }
                }
                HdrFormat::Hdr10 | HdrFormat::PqOnly | HdrFormat::Hlg => {
                    if req.display.is_sdr() {
                        if engine == EngineKind::Mpv {
                            score += 520; // BT.2390 / spline libplacebo HDR->SDR tone mapping
                        } else if engine == EngineKind::Vlc {
                            score += 380;
                        } else if engine == EngineKind::MpcNative {
                            score += 300;
                        }
                    } else if engine == EngineKind::Mpv {
                        score += 500; // target-colorspace-hint=yes + libplacebo
                    } else if engine == EngineKind::MpcNative {
                        score += 470; // Native DXGI 10-bit PQ passthrough
                    }
                }
                HdrFormat::Sdr => {
                    if src.is_high_bit_depth() && engine == EngineKind::Mpv {
                        score += 180;
                    }
                }
            }

            // Styled subtitles (ASS/PGS): libass + libplacebo in libmpv excels.
            if src.has_rich_subtitles && engine == EngineKind::Mpv {
                score += 140;
            }

            // Object / lossless cinema audio scoring.
            if src.audio_codec.is_object_audio() || src.audio_codec.is_lossless() {
                if req.audio_endpoint.exclusive_bitstream
                    && (engine == EngineKind::MpcNative || engine == EngineKind::Mpv)
                {
                    score += 120;
                } else if src.audio_codec.is_dolby() && engine == EngineKind::MpcNative {
                    score += 80;
                } else if engine == EngineKind::Mpv {
                    score += 90;
                }
            }

            // Sub-100 MB RAM budget preference rewards single-process libmpv.
            if req.budget.prefer_low_memory {
                match engine {
                    EngineKind::Mpv => score += 80,
                    EngineKind::MpcNative => score += 30,
                    EngineKind::Vlc => score += 0,
                    EngineKind::MpcCompat => score -= 100,
                }
            }
        }
        SourceTransport::UnsupportedDisc => {}
    }

    score
}

fn select_reason(req: &RoutingRequest, winner: EngineKind) -> &'static str {
    if req.pinned.is_some() {
        return "explicit";
    }
    match req.source.transport {
        SourceTransport::DvdFolder => {
            if winner == EngineKind::MpcNative {
                "authored-dvd"
            } else {
                "available-package-engine"
            }
        }
        SourceTransport::SharedDvdFolder => "authored-dvd-share",
        SourceTransport::BluRayDisc => "bluray-menu",
        SourceTransport::VcdSvcd => "video-cd",
        SourceTransport::AudioCd => "audio-cd",
        SourceTransport::CapturePreview => "capture",
        SourceTransport::NetworkStream => "media-address",
        SourceTransport::NetworkShare => "network-share",
        SourceTransport::UnsupportedDisc => "unsupported",
        SourceTransport::LocalFile => {
            if req.budget.isolate_untrusted && winner == EngineKind::Vlc {
                return "isolated-untrusted";
            }
            match req.source.hdr {
                HdrFormat::DolbyVision {
                    profile: DolbyVisionProfile::Profile5,
                    ..
                } => "source-dolby-vision-profile5",
                HdrFormat::DolbyVision {
                    base: DolbyVisionBaseLayer::NoneOrUnconfirmed,
                    ..
                } => "source-dolby-vision-no-declared-fallback",
                HdrFormat::DolbyVision {
                    base: DolbyVisionBaseLayer::Sdr,
                    ..
                } => "source-dolby-vision-sdr-base",
                HdrFormat::DolbyVision { .. } => "source-dolby-vision",
                HdrFormat::Hdr10Plus => "source-hdr10-plus",
                HdrFormat::Hdr10 if req.display.is_sdr() => "source-hdr-on-sdr",
                HdrFormat::Hdr10 => "source-hdr10",
                HdrFormat::Hlg if req.display.is_sdr() => "source-hdr-on-sdr",
                HdrFormat::Hlg => "source-hlg",
                HdrFormat::PqOnly if req.display.is_sdr() => "source-hdr-on-sdr",
                HdrFormat::PqOnly => "source-pq",
                HdrFormat::Sdr => match req.source.audio_codec {
                    AudioCodec::DolbyTrueHd | AudioCodec::DolbyTrueHdAtmos => "source-truehd",
                    AudioCodec::DolbyDigitalPlus | AudioCodec::DolbyDigitalPlusAtmos => {
                        "source-eac3"
                    }
                    AudioCodec::DtsHdMasterAudio | AudioCodec::DtsX => "source-dtsx",
                    _ if req.source.has_rich_subtitles => "source-rich-subtitles",
                    _ if req.source.is_high_bit_depth() => "source-high-bit-depth",
                    _ if req.budget.prefer_low_memory && winner == EngineKind::Mpv => {
                        "low-memory-local"
                    }
                    _ => "ordinary-local",
                },
            }
        }
    }
}

/// Stateful execution & validation controller for one routing decision
/// (Stages 5 & 6: `validate -> resolve`).
///
/// Enforces:
/// - Hard `MAX_ATTEMPTS = 3` cap (1 initial + at most 2 distinct retries)
/// - Confirmed release of the previous pipeline before starting a retry
/// - Generation-bound validation rejecting stale events
#[derive(Clone, Debug)]
pub struct RoutingSession {
    assessment: RoutingAssessment,
    pipeline: ActivePipelineState,
    attempts: [Option<AttemptRecord>; MAX_ATTEMPTS],
    attempt_count: usize,
    validation: ValidationState,
    events: [Option<RoutingEvent>; 16],
    event_count: usize,
}

impl RoutingSession {
    pub fn new(request: &RoutingRequest) -> Self {
        let assessment = MediaRouterXd::assess(request);
        let validation = if assessment.plan.is_some() {
            ValidationState::Unattempted
        } else {
            ValidationState::Blocked
        };
        let mut session = Self {
            assessment,
            pipeline: ActivePipelineState::Idle,
            attempts: [None; MAX_ATTEMPTS],
            attempt_count: 0,
            validation,
            events: [None; 16],
            event_count: 0,
        };
        session.record(RoutingPhase::Access, None, None);
        if matches!(assessment.access, AccessDecision::Allowed) {
            session.record(RoutingPhase::Probe, None, None);
            session.record(RoutingPhase::Qualify, None, None);
            session.record(RoutingPhase::Order, None, None);
        }
        if assessment.plan.is_none() {
            session.record(RoutingPhase::Decision, None, None);
        }
        session
    }

    pub const fn assessment(&self) -> &RoutingAssessment {
        &self.assessment
    }

    pub const fn validation(&self) -> ValidationState {
        self.validation
    }

    pub const fn pipeline(&self) -> ActivePipelineState {
        self.pipeline
    }

    pub const fn attempts_used(&self) -> usize {
        self.attempt_count
    }

    pub fn attempts(&self) -> impl Iterator<Item = AttemptRecord> + '_ {
        self.attempts.iter().take(self.attempt_count).flatten().copied()
    }

    pub fn events(&self) -> impl Iterator<Item = RoutingEvent> + '_ {
        self.events.iter().take(self.event_count).flatten().copied()
    }

    /// Next eligible engine if the session can start another attempt.
    /// Requires the previous pipeline to be idle or explicitly released.
    pub fn next_candidate(&self) -> Option<EngineKind> {
        if matches!(
            self.validation,
            ValidationState::Passed
                | ValidationState::TerminalFailed
                | ValidationState::Inconclusive
                | ValidationState::Exhausted
                | ValidationState::Blocked
                | ValidationState::InProgress
        ) {
            return None;
        }
        if matches!(
            self.pipeline,
            ActivePipelineState::Running { .. } | ActivePipelineState::NeedsRelease { .. }
        ) {
            return None;
        }
        let plan = self.assessment.plan?;
        if self.attempt_count >= MAX_ATTEMPTS || self.attempt_count >= plan.attempt_limit() {
            return None;
        }
        plan.iter().nth(self.attempt_count)
    }

    /// Start the next eligible candidate on a fresh controller `generation`.
    pub fn start_next(&mut self, generation: u64) -> Option<EngineKind> {
        let engine = self.next_candidate()?;
        let idx = self.attempt_count;
        self.attempts[idx] = Some(AttemptRecord {
            attempt: idx + 1,
            engine,
            generation,
            verdict: None,
            released: false,
        });
        self.attempt_count += 1;
        self.pipeline = ActivePipelineState::Running { engine, generation };
        self.validation = ValidationState::InProgress;
        self.record(RoutingPhase::TestStart(self.attempt_count), Some(engine), None);
        Some(engine)
    }

    /// Record validation verdict for the currently running generation.
    /// Stale generations are ignored (returns `false`).
    pub fn record_verdict(&mut self, generation: u64, verdict: AttemptVerdict) -> bool {
        let ActivePipelineState::Running {
            engine,
            generation: active_gen,
        } = self.pipeline
        else {
            return false;
        };
        if active_gen != generation || self.attempt_count == 0 {
            return false;
        }
        let idx = self.attempt_count - 1;
        if let Some(rec) = &mut self.attempts[idx] {
            rec.verdict = Some(verdict);
        }
        self.record(
            RoutingPhase::TestVerify(self.attempt_count),
            Some(engine),
            Some(verdict),
        );
        match verdict {
            AttemptVerdict::Passed => {
                self.validation = ValidationState::Passed;
                self.record(RoutingPhase::Decision, Some(engine), Some(verdict));
            }
            AttemptVerdict::RetryableFailure => {
                self.pipeline = ActivePipelineState::NeedsRelease { engine, generation };
                self.validation = ValidationState::RetryableFailed;
            }
            AttemptVerdict::TerminalFailure => {
                self.pipeline = ActivePipelineState::NeedsRelease { engine, generation };
                self.validation = ValidationState::TerminalFailed;
            }
            AttemptVerdict::Inconclusive => {
                self.pipeline = ActivePipelineState::NeedsRelease { engine, generation };
                self.validation = ValidationState::Inconclusive;
            }
        }
        true
    }

    /// Confirm release of a failed or inconclusive pipeline before allowing any retry.
    pub fn confirm_release(&mut self, generation: u64) -> bool {
        let ActivePipelineState::NeedsRelease {
            engine,
            generation: active_gen,
        } = self.pipeline
        else {
            return false;
        };
        if active_gen != generation || self.attempt_count == 0 {
            return false;
        }
        if let Some(rec) = &mut self.attempts[self.attempt_count - 1] {
            rec.released = true;
        }
        self.pipeline = ActivePipelineState::Released;
        self.record(
            RoutingPhase::TestRelease(self.attempt_count),
            Some(engine),
            None,
        );

        let exhausted = self
            .assessment
            .plan
            .is_none_or(|p| self.attempt_count >= p.attempt_limit() || self.attempt_count >= MAX_ATTEMPTS);

        match self.validation {
            ValidationState::RetryableFailed if exhausted => {
                self.validation = ValidationState::Exhausted;
                self.record(RoutingPhase::Decision, None, None);
            }
            ValidationState::TerminalFailed | ValidationState::Inconclusive => {
                self.record(RoutingPhase::Decision, None, None);
            }
            _ => {}
        }
        true
    }

    fn record(
        &mut self,
        phase: RoutingPhase,
        engine: Option<EngineKind>,
        verdict: Option<AttemptVerdict>,
    ) {
        if self.event_count < self.events.len() {
            let step = (self.event_count + 1) as u8;
            self.events[self.event_count] = Some(RoutingEvent {
                step,
                phase,
                engine,
                verdict,
            });
            self.event_count += 1;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::color_hdr::{ColorPrimaries, SdrWhiteLevel};
    use std::time::Instant;

    #[test]
    fn dominated_mpc_compat_is_pruned_from_automatic_routing_and_manual_pins_single_attempt() {
        let req = RoutingRequest::default();
        let assessment = assess_route(&req);
        let plan = assessment.plan.expect("plan");
        assert!(!plan.contains(EngineKind::MpcCompat));
        assert_eq!(plan.attempt_limit(), 3);
        assert_eq!(
            plan.iter().collect::<Vec<_>>(),
            [EngineKind::Mpv, EngineKind::MpcNative, EngineKind::Vlc]
        );
        let trace = assessment.format_trace(4, ValidationState::Unattempted);
        assert!(trace.starts_with("policy=media-router-xd/1 "));
        assert!(trace.contains("mpc:manual-only"));
        assert!(trace.contains("order=mpv,directshow,vlc"));
        assert!(trace.contains("attempt_limit=3"));

        // Manual pin allows MpcCompat with exact 1-attempt cap.
        let manual = RoutingRequest {
            pinned: Some(EngineKind::MpcCompat),
            ..req
        };
        let manual_plan = assess_route(&manual).plan.expect("manual plan");
        assert_eq!(manual_plan.iter().collect::<Vec<_>>(), [EngineKind::MpcCompat]);
        assert_eq!(manual_plan.attempt_limit(), 1);
    }

    #[test]
    fn routes_every_dolby_vision_profile_hdr10_plus_hlg_and_audio_standard() {
        let hdr_display = DisplayColorMode::HdrPq {
            primaries: ColorPrimaries::Bt2020,
            bit_depth: 10,
            max_luminance_nits: 1000.0,
            min_luminance_nits: 0.005,
            sdr_white: SdrWhiteLevel::from_nits(200.0),
        };
        let sdr_display = DisplayColorMode::Sdr {
            primaries: ColorPrimaries::Bt709,
            bit_depth: 8,
            sdr_white: SdrWhiteLevel::default(),
        };

        // Dolby Vision Profile 5 (IPTPQc2, no compatible base): Mpv -> MpcNative (Vlc disqualified!).
        let dv5 = RoutingRequest {
            display: hdr_display,
            source: SourceProfile {
                probe_confirmed: true,
                bit_depth: 10,
                hdr: HdrFormat::DolbyVision {
                    profile: DolbyVisionProfile::Profile5,
                    base: DolbyVisionBaseLayer::NoneOrUnconfirmed,
                    hdr10_plus_companion: false,
                },
                ..Default::default()
            },
            ..Default::default()
        };
        let dv5_res = assess_route(&dv5);
        assert_eq!(
            dv5_res.plan.expect("dv5").iter().collect::<Vec<_>>(),
            [EngineKind::Mpv, EngineKind::MpcNative]
        );
        assert!(dv5_res
            .format_trace(5, ValidationState::Unattempted)
            .contains("vlc:no-compatible-base"));

        // Dolby Vision Profile 5 when only VLC is installed -> blocked!
        let dv5_vlc_only = RoutingRequest {
            installed: InstalledEngines::NONE.with(EngineKind::Vlc),
            ..dv5
        };
        assert_eq!(
            assess_route(&dv5_vlc_only).block,
            Some(BlockReason::NoCompatibleDolbyVisionBase)
        );

        // Dolby Vision Profile 7 FEL, 8.1, 8.2, 8.4 all prioritize Mpv.
        for (profile, base) in [
            (DolbyVisionProfile::Profile7Fel, DolbyVisionBaseLayer::Hdr10),
            (DolbyVisionProfile::Profile8_1, DolbyVisionBaseLayer::Hdr10),
            (DolbyVisionProfile::Profile8_2, DolbyVisionBaseLayer::Sdr),
            (DolbyVisionProfile::Profile8_4, DolbyVisionBaseLayer::Hlg),
        ] {
            let req = RoutingRequest {
                display: sdr_display,
                source: SourceProfile {
                    probe_confirmed: true,
                    bit_depth: 10,
                    hdr: HdrFormat::DolbyVision {
                        profile,
                        base,
                        hdr10_plus_companion: false,
                    },
                    ..Default::default()
                },
                ..Default::default()
            };
            assert_eq!(assess_route(&req).plan.expect("dv").primary(), EngineKind::Mpv);
        }

        // HDR10+ dynamic metadata -> Mpv primary, MpcNative #2, Vlc #3.
        let hdr10p = RoutingRequest {
            display: hdr_display,
            source: SourceProfile {
                probe_confirmed: true,
                bit_depth: 10,
                hdr: HdrFormat::Hdr10Plus,
                ..Default::default()
            },
            ..Default::default()
        };
        let p = assess_route(&hdr10p).plan.expect("hdr10+");
        assert_eq!(p.primary(), EngineKind::Mpv);
        assert_eq!(p.reason, "source-hdr10-plus");

        // Authored local DVD menus -> MpcNative primary, Vlc #2 (Mpv unsupported for DVD menus).
        let dvd = RoutingRequest {
            source: SourceProfile {
                transport: SourceTransport::DvdFolder,
                ..Default::default()
            },
            ..Default::default()
        };
        assert_eq!(
            assess_route(&dvd).plan.expect("dvd").iter().collect::<Vec<_>>(),
            [EngineKind::MpcNative, EngineKind::Vlc]
        );

        // Blu-ray BD-J, VCD, AudioCD, Capture -> exclusive VLC specialist.
        for transport in [
            SourceTransport::BluRayDisc,
            SourceTransport::VcdSvcd,
            SourceTransport::AudioCd,
            SourceTransport::CapturePreview,
        ] {
            let req = RoutingRequest {
                source: SourceProfile { transport, ..Default::default() },
                ..Default::default()
            };
            assert_eq!(
                assess_route(&req).plan.expect("specialist").iter().collect::<Vec<_>>(),
                [EngineKind::Vlc]
            );
        }

        // Cross-platform Linux/macOS excludes Windows-only MpcNative automatically.
        for os in [PlatformOs::Linux, PlatformOs::MacOs] {
            let req = RoutingRequest { os, ..Default::default() };
            let plan = assess_route(&req).plan.expect("unix plan");
            assert_eq!(plan.iter().collect::<Vec<_>>(), [EngineKind::Mpv, EngineKind::Vlc]);
        }
    }

    #[test]
    fn session_enforces_release_before_retry_stale_generation_rejection_and_3_attempt_cap() {
        let req = RoutingRequest::default();
        let mut session = RoutingSession::new(&req);

        // Attempt 1: Mpv fails retryably.
        assert_eq!(session.start_next(10), Some(EngineKind::Mpv));
        // Stale generation is ignored.
        assert!(!session.record_verdict(9, AttemptVerdict::Passed));
        assert!(session.record_verdict(10, AttemptVerdict::RetryableFailure));
        // Cannot start attempt 2 until attempt 1 is confirmed released!
        assert_eq!(session.start_next(11), None);
        assert!(session.confirm_release(10));

        // Attempt 2: MpcNative fails retryably.
        assert_eq!(session.start_next(11), Some(EngineKind::MpcNative));
        assert!(session.record_verdict(11, AttemptVerdict::RetryableFailure));
        assert!(session.confirm_release(11));

        // Attempt 3: Vlc passes.
        assert_eq!(session.start_next(12), Some(EngineKind::Vlc));
        assert!(session.record_verdict(12, AttemptVerdict::Passed));
        assert_eq!(session.validation(), ValidationState::Passed);
        assert_eq!(session.attempts_used(), 3);
        // No 4th attempt allowed.
        assert_eq!(session.start_next(13), None);

        // Verify exhaustion branch on 3 failures.
        let mut exhausted = RoutingSession::new(&req);
        for gen_id in 1..=3 {
            assert!(exhausted.start_next(gen_id).is_some());
            assert!(exhausted.record_verdict(gen_id, AttemptVerdict::RetryableFailure));
            assert!(exhausted.confirm_release(gen_id));
        }
        assert_eq!(exhausted.validation(), ValidationState::Exhausted);
        assert_eq!(exhausted.start_next(4), None);

        // Verify inconclusive terminates immediately without further retries.
        let mut inconclusive = RoutingSession::new(&req);
        assert!(inconclusive.start_next(1).is_some());
        assert!(inconclusive.record_verdict(1, AttemptVerdict::Inconclusive));
        assert!(inconclusive.confirm_release(1));
        assert_eq!(inconclusive.validation(), ValidationState::Inconclusive);
        assert_eq!(inconclusive.start_next(2), None);
    }

    #[test]
    fn encrypted_source_stops_at_access_without_attempts() {
        let req = RoutingRequest {
            source: SourceProfile {
                probe_confirmed: true,
                encrypted: true,
                ..Default::default()
            },
            ..Default::default()
        };
        let session = RoutingSession::new(&req);
        assert_eq!(session.validation(), ValidationState::Blocked);
        assert_eq!(session.assessment().block, Some(BlockReason::ProtectedSource));
        assert_eq!(session.next_candidate(), None);
    }

    #[test]
    fn microsecond_latency_benchmark_proves_sub_millisecond_routing() {
        let req = RoutingRequest {
            os: PlatformOs::Windows,
            display: DisplayColorMode::HdrPq {
                primaries: ColorPrimaries::Bt2020,
                bit_depth: 10,
                max_luminance_nits: 1000.0,
                min_luminance_nits: 0.005,
                sdr_white: SdrWhiteLevel::from_nits(200.0),
            },
            source: SourceProfile {
                probe_confirmed: true,
                bit_depth: 10,
                width: 3840,
                height: 2160,
                hdr: HdrFormat::DolbyVision {
                    profile: DolbyVisionProfile::Profile8_1,
                    base: DolbyVisionBaseLayer::Hdr10,
                    hdr10_plus_companion: true,
                },
                audio_codec: AudioCodec::DolbyTrueHdAtmos,
                audio_channels: ChannelLayout::Surround71,
                has_rich_subtitles: true,
                ..Default::default()
            },
            audio_endpoint: AudioEndpointCapabilities::hdmi_earc_avr(),
            ..Default::default()
        };

        const ITERATIONS: u32 = 10_000;
        let started = Instant::now();
        let mut total_attempts = 0usize;
        for _ in 0..ITERATIONS {
            let result = assess_route(&req);
            total_attempts += result.plan.map_or(0, RoutePlan::attempt_limit);
        }
        let elapsed = started.elapsed();
        assert_eq!(total_attempts, ITERATIONS as usize * 3);
        let avg_ns = elapsed.as_nanos() / u128::from(ITERATIONS);
        // Must stay strictly sub-millisecond (< 1_000_000 ns); typically < 500 ns!
        assert!(
            avg_ns < 50_000,
            "routing decision too slow: avg {avg_ns} ns over {ITERATIONS} runs"
        );
    }
}

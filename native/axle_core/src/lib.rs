//! Cross-platform pure-Rust core for Axle Player.
//!
//! This crate has zero OS/Windows FFI dependencies and forbids `unsafe` code so
//! that routing policy, HDR/Dolby Vision color standards, Dolby/DTS audio
//! standards, RTX VSR eligibility policy, and canonical media extension lists
//! compile and test identically on Windows, Linux, and macOS (`BUG-055`).
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

pub mod audio_standards;
pub mod color_hdr;
pub mod media_extensions;
pub mod routing;
pub mod rtx_vsr;

pub use audio_standards::{
    AudioCodec, AudioDeliveryMode, AudioDeliveryPlan, AudioEndpointCapabilities, AudioOutputBackend,
    ChannelLayout, LoudnessMetrics, LoudnessStandard, negotiate_audio_delivery,
};
pub use color_hdr::{
    ChromaticityPoint, ColorPrimaries, ContentLightLevel, DisplayColorBackend, DisplayColorMode,
    DisplaySurfacePlan, DolbyVisionBaseLayer, DolbyVisionProfile, HdrFormat,
    LinuxColorDisplayBackend, LinuxDisplayProtocol, MacOsMetalEdrBackend, MasteringDisplayVolume,
    PlatformOs, SdrWhiteLevel, SurfacePixelFormat, TransferCharacteristics,
    WindowsDxgiDisplayBackend,
};
pub use media_extensions::{
    ExtensionKind, LIBRARY_EXTENSIONS_SPEC, classify_extension, classify_path,
    is_audio_extension, is_media_extension, is_playlist_extension, is_video_extension,
};
pub use routing::{
    AccessDecision, AccessPolicy, ActivePipelineState, AttemptRecord, AttemptVerdict, BlockReason,
    CandidateQualification, EngineKind, MAX_ATTEMPTS, MODEL_VERSION, MediaRouterXd, Qualification,
    ResourceBudget, RoutePlan, RoutingAssessment, RoutingEvent, RoutingPhase, RoutingRequest,
    RoutingSession, SourceProfile, SourceTransport, ValidationState, assess_route,
};
pub use rtx_vsr::{RtxPolicy, RtxStatusFlags, RtxToggleState};

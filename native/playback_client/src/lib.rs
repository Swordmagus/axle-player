//! Windows UI client for the native playback controller. No UI toolkit is required.
//! Player owns a UI-thread native endpoint. Polled surface handles remain borrowed.
//! Library and thumbnail operations are independent of a playback session.
#![deny(unsafe_op_in_unsafe_fn)]
#![cfg_attr(not(test), deny(clippy::undocumented_unsafe_blocks))]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

pub use axle_core;
pub use axle_core::{audio_standards, color_hdr, media_extensions, rtx_vsr};

mod ffi;
pub mod library;
mod model;
mod native_diagnostic;
mod output_evidence;
pub mod popup_windows;
pub mod process_identity;
pub mod queue;
pub mod routing;
mod session;
mod source_evidence;
pub mod viewport;
pub mod windows_appearance;
pub mod windows_input;

pub use model::*;
pub use native_diagnostic::NativeDiagnostic;
pub use session::{ActiveFormats, Player, StateNotifier, WaitOutcome};

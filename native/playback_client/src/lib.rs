//! Windows UI client for the native playback controller. No UI toolkit is required.
//! Player owns a UI-thread native endpoint. Polled surface handles remain borrowed.
//! Library and thumbnail operations are independent of a playback session.
#![deny(unsafe_op_in_unsafe_fn)]

mod ffi;
pub mod library;
mod model;
mod native_diagnostic;
mod output_evidence;
pub mod popup_windows;
pub mod process_identity;
pub mod windows_appearance;
pub mod windows_input;
pub mod queue;
pub mod routing;
mod source_evidence;
mod session;
pub mod viewport;

pub use model::*;
pub use native_diagnostic::NativeDiagnostic;
pub use session::{ActiveFormats, Player};

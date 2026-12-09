//! Windows UI client for the native playback controller. No UI toolkit is required.
//! Player owns a UI-thread native endpoint. Polled surface handles remain borrowed.
//! Library and thumbnail operations are independent of a playback session.

mod ffi;
pub mod library;
mod model;
pub mod queue;
pub mod routing;
mod session;
pub mod viewport;

pub use model::*;
pub use session::Player;

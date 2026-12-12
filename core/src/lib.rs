//! ILLUMINATI core.
//!
//! The overlay keeps its Win32 + D3D11 shell and its ImGui front end. This crate takes over the
//! parts that are pure state and therefore testable without a game: the configuration document,
//! the frame telemetry and the global hotkey state. Everything is exposed through `ffi` and linked
//! as a static library, so the shipped binary is still a single `roblox_external.exe`.
//!
//! Deliberately dependency-free. The overlay has to build on machines with no network access, and
//! a hand-written parser for a format we own is less risk than a supply chain for it.

// The C ABI functions are all `unsafe extern "C"` already; their bodies dereference caller
// pointers directly, which is the whole point of the module.
#![allow(unsafe_op_in_unsafe_fn)]

pub mod ffi;
pub mod ini;
pub mod keys;
pub mod store;
pub mod telemetry;
pub mod theme;

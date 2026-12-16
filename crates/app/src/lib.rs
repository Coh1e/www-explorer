//! Shared catalogue, navigation and browser runtime.
pub mod catalog;
pub mod model;

#[cfg(target_arch = "wasm32")]
mod web;

// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

//! Toolchain smoke test: allocates through the Rust standard library built
//! for wasm32-unknown-emscripten and returns to C++.

/// Sums `len` values after sorting a heap copy of them.
///
/// # Safety
///
/// `values` must point to `len` readable `u32`s.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn shot_wasm_smoke_sum(values: *const u32, len: usize) -> u32 {
    // SAFETY: The caller guarantees `len` readable values.
    let mut copy = unsafe { std::slice::from_raw_parts(values, len) }.to_vec();
    copy.sort_unstable();
    let text = format!("{copy:?}");
    copy.iter().sum::<u32>() + text.len() as u32
}

// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef THIRD_PARTY_BLINK_RENDERER_PLATFORM_HEAP_WASM_HEAP_PLATFORM_H_
#define THIRD_PARTY_BLINK_RENDERER_PLATFORM_HEAP_WASM_HEAP_PLATFORM_H_

#include <memory>

#include "cppgc/platform.h"

namespace blink {

// The cppgc platform of a single-threaded WebAssembly instance.
//
// cppgc::DefaultPlatform cannot be used there: it starts at least one worker
// thread in its constructor, and its page allocator trims an over-sized
// mapping down to the alignment it wants, which Emscripten's mmap cannot do.
// This one has no task runner and no jobs, which atomic marking and sweeping
// never ask for, and takes its pages from the C heap.
std::shared_ptr<cppgc::Platform> CreateWasmHeapPlatform();

}  // namespace blink

#endif  // THIRD_PARTY_BLINK_RENDERER_PLATFORM_HEAP_WASM_HEAP_PLATFORM_H_

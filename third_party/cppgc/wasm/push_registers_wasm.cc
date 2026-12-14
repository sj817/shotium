// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The WebAssembly counterpart of v8/src/heap/base/asm/*/push_registers_asm.cc.
//
// Those spill the callee-saved registers so that a conservative scan of the
// stack sees every pointer a caller is holding. WebAssembly has no registers
// to spill, and no equivalent either: locals and the operand stack live
// outside linear memory, where nothing in the module can read them. Only
// values whose address is taken are on the stack this hands to the callback.
//
// A conservative collection is therefore incomplete here. The embedder has to
// collect where no frame holds a heap pointer in a local, and say so with
// StackState::kNoHeapPointers; see blink's thread_state.cc.

#include <emscripten/stack.h>

#include "src/heap/base/stack.h"

namespace heap::base {

extern "C" void PushAllRegistersAndIterateStack(
    Stack* stack,
    void* argument,
    Stack::IterateStackCallback callback) {
  callback(stack, argument,
           reinterpret_cast<void*>(emscripten_stack_get_current()));
}

}  // namespace heap::base

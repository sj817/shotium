// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The parts of PlatformThread each platform supplies, for a WebAssembly
// instance. It has one thread and no scheduler underneath it, so a thread
// type is recorded by the callers that track it and changes nothing here.

#include "base/threading/platform_thread.h"

#include <string>

#include "base/message_loop/message_pump_type.h"
#include "base/threading/platform_thread_internal_posix.h"

namespace base {

namespace internal {

bool CanSetThreadTypeToRealtimeAudio() {
  return false;
}

void SetCurrentThreadTypeImpl(ThreadType thread_type,
                              MessagePumpType pump_type_hint) {}

int ThreadTypeToNiceValue(ThreadType thread_type) {
  return 0;
}

}  // namespace internal

// static
void PlatformThreadBase::SetName(const std::string& name) {
  SetNameCommon(name);
}

}  // namespace base

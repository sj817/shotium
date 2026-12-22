// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "base/system/sys_info.h"

#include <emscripten/heap.h>

#include "base/byte_size.h"

namespace base {

// static
ByteSize SysInfo::AmountOfTotalPhysicalMemoryImpl() {
  // The most linear memory this instance may grow to. There is no machine to
  // ask about beyond it.
  return ByteSize(emscripten_get_heap_max());
}

}  // namespace base

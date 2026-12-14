// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// PathService's platform keys for a WebAssembly instance.
//
// Emscripten's filesystem is in memory and starts empty. These name places in
// it, so that code asking where it was loaded from gets an answer; none of
// them holds a file unless the embedder puts one there.

#include "base/base_paths.h"
#include "base/files/file_path.h"

namespace base {

bool PathProviderPosix(int key, FilePath* result) {
  switch (key) {
    case FILE_EXE:
    case FILE_MODULE:
      // No executable exists as a file. Its directory is what DIR_EXE,
      // DIR_MODULE and DIR_ASSETS are derived from.
      *result = FilePath("/shotium/shotium.wasm");
      return true;
    case DIR_CACHE:
      *result = FilePath("/shotium/cache");
      return true;
  }
  return false;
}

}  // namespace base

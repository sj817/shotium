// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "third_party/blink/renderer/platform/heap/wasm_heap_platform.h"

#include <emscripten/emscripten.h>
#include <stdlib.h>
#include <string.h>

namespace blink {

namespace {

// Pages out of the C heap.
//
// Linear memory has no pages to protect, decommit or hand back, so the
// permission calls succeed without doing anything and a released range is
// cleared instead: the heap expects a page it gets back to read as zero.
class WasmPageAllocator final : public cppgc::PageAllocator {
 public:
  // The unit the heap rounds its reservations to, not a property of the
  // memory underneath. It has to divide cppgc's page and guard page sizes.
  size_t AllocatePageSize() override { return 4096; }
  size_t CommitPageSize() override { return 4096; }

  void SetRandomMmapSeed(int64_t seed) override {}
  void* GetRandomMmapAddr() override { return nullptr; }

  void* AllocatePages(void* address,
                      size_t length,
                      size_t alignment,
                      Permission permissions) override {
    void* pages = nullptr;
    if (posix_memalign(&pages, alignment, length) != 0) {
      return nullptr;
    }
    return memset(pages, 0, length);
  }

  bool FreePages(void* address, size_t length) override {
    free(address);
    return true;
  }

  // A heap allocation is released whole or not at all.
  bool ReleasePages(void* address, size_t length, size_t new_length) override {
    return false;
  }

  bool SetPermissions(void* address,
                      size_t length,
                      Permission permissions) override {
    return true;
  }

  bool RecommitPages(void* address,
                     size_t length,
                     Permission permissions) override {
    return true;
  }

  bool DiscardSystemPages(void* address, size_t size) override {
    memset(address, 0, size);
    return true;
  }

  bool DecommitPages(void* address, size_t size) override {
    memset(address, 0, size);
    return true;
  }
};

class WasmHeapPlatform final : public cppgc::Platform {
 public:
  cppgc::PageAllocator* GetPageAllocator() override { return &page_allocator_; }

  double MonotonicallyIncreasingTime() override {
    return emscripten_get_now() / 1000.0;
  }

 private:
  WasmPageAllocator page_allocator_;
};

}  // namespace

std::shared_ptr<cppgc::Platform> CreateWasmHeapPlatform() {
  return std::make_shared<WasmHeapPlatform>();
}

}  // namespace blink

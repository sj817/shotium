// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

extern "C" uint32_t shot_wasm_smoke_sum(const uint32_t* values, size_t len);

int main() {
  const uint32_t values[] = {30, 10, 20};
  // 72: the values sum to 60 and "[10, 20, 30]" is twelve characters.
  printf("rust sum: %u\n", shot_wasm_smoke_sum(values, 3));
  return 0;
}

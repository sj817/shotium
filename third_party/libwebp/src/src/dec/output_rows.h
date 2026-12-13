// Copyright 2026 The Shot Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef WEBP_DEC_OUTPUT_ROWS_H_
#define WEBP_DEC_OUTPUT_ROWS_H_

#include "../webp/decode.h"

#ifdef __cplusplus
extern "C" {
#endif

// Shotium internal. Deliver a complete static frame in top-to-bottom batches.
// Each batch has exactly width * 4 bytes per row. Its storage is only valid
// during put(). Discard any rows already delivered on decode failure.
typedef struct {
  int width;
  int height;
  void* context;
  void (*put)(void* context, const uint8_t* pixels, int width, int rows);
} WebPRowOutput;

int WebPDecodeRows(const uint8_t* data, size_t size, WEBP_CSP_MODE colorspace,
                   const WebPRowOutput* rows);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // WEBP_DEC_OUTPUT_ROWS_H_

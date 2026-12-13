// Copyright 2026 The Shot Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef WEBP_ENC_PICTURE_CSP_ENC_H_
#define WEBP_ENC_PICTURE_CSP_ENC_H_

#include "../webp/encode.h"

#ifdef __cplusplus
extern "C" {
#endif

// Shotium internal. Import unpremultiplied RGBA/BGRA into an allocated
// YUV(A) picture. Disjoint full chroma rows may be filled concurrently.
int WebPPictureImport32Rows(WebPPicture* picture, int top, int rows,
                            const uint8_t* pixels, int stride, int bgra);

// Optional pic->user_data for WebPEncodeLosslessInPlace only. All complete
// rows [0, end) may be discarded. Other encoders never call this function.
typedef struct {
  void* context;
  void (*release)(void* context, int end);
} WebPConsumedRows;

// Shotium internal. The caller must own every input pixel exclusively and
// must not use them after this call, including on an encoding error.
int WebPEncodeLosslessInPlace(const WebPConfig* config, WebPPicture* pic);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // WEBP_ENC_PICTURE_CSP_ENC_H_

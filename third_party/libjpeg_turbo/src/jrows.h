/*
 * Copyright 2026 The Chromium Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */
#ifndef SHOTIUM_JPEG_ROWS_H_
#define SHOTIUM_JPEG_ROWS_H_

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct jpeg_decompress_struct;

/* Read a complete progressive JPEG into a caller-owned 32-bit surface.
 * The caller supplies an initialized header with the desired output size,
 * channel order, IDCT and upsampling options. Failure leaves that header
 * intact but the entire destination must be discarded or overwritten. */
int ShotJpegReadProgressive(const unsigned char *data, size_t size,
                           const struct jpeg_decompress_struct *params,
                           unsigned char *pixels, size_t stride);

/* The destination holds two rows. Consume them synchronously before
 * returning; the last batch may contain just one. Any failure invalidates
 * all batches, including those that have already been consumed. */
typedef void (*ShotJpegConsumeRows)(void *context, unsigned int count);
int ShotJpegReadProgressiveBatches(
    const unsigned char *data, size_t size,
    const struct jpeg_decompress_struct *params, unsigned char *pixels,
    size_t stride, ShotJpegConsumeRows consume, void *context);

#ifdef JPEG_INTERNALS
/* Bind a mask to each block of a complete, non-suspending batch. */
void ShotJpegTrackBlocks(j_decompress_ptr cinfo, JBLOCKROW first,
                         unsigned long long *masks);
#endif

#ifdef __cplusplus
}
#endif

#endif  /* SHOTIUM_JPEG_ROWS_H_ */

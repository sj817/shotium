// Copyright 2026 The Shot Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef SHOT_SHOT_PNG_H_
#define SHOT_SHOT_PNG_H_

#include <cstddef>
#include <cstdint>
#include <optional>

#include "base/containers/heap_array.h"
#include "base/containers/span.h"

class SkPixmap;

namespace shot::png {

// A PNG chunk has an eight-byte length/type prefix and a four-byte CRC.
inline constexpr size_t kFramingBytes = 12;

// An empty reference selects Sub for the first row of an independent strip.
// Otherwise subtract the row above (Up). Pixels are opaque BGRA or RGBA.
void FilterRgb(base::span<const uint8_t> row,
               base::span<const uint8_t> above,
               base::span<uint8_t> out,
               bool bgra);

// As above, with four unpremultiplied components per pixel.
void FilterRgba(base::span<const uint8_t> row,
                base::span<const uint8_t> above,
                base::span<uint8_t> out);

struct Strip {
  base::HeapArray<uint8_t> chunk;
  uint32_t adler;
};

// Returns a byte-aligned, non-final raw deflate stream with space for IDAT
// framing. Handles repeating RGB or RGBA strips and selected opaque photos.
// All other strips use the standard zlib path.
std::optional<Strip> TryCompress(const SkPixmap& pixels, bool opaque);

}  // namespace shot::png

#endif  // SHOT_SHOT_PNG_H_

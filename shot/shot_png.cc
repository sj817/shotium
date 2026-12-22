// Copyright 2026 The Shot Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "shot/shot_png.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "base/check_op.h"
#include "base/compiler_specific.h"
#include "base/cpu.h"
#include "base/numerics/byte_conversions.h"
#include "build/build_config.h"
#include "third_party/skia/include/core/SkPixmap.h"
#include "third_party/zlib/zlib.h"

#if defined(ARCH_CPU_X86_FAMILY) && defined(__clang__)
#include <tmmintrin.h>
#elif defined(ARCH_CPU_ARM64)
#include <arm_neon.h>
#elif defined(__wasm_simd128__)
#include <wasm_simd128.h>
#endif

namespace shot::png {
namespace {

using Row = base::span<const uint8_t>;

// For photographs, prediction and literal frequencies do most of the work.
// For text, tiles and gradients, zlib's longer-distance matches are valuable.
// Sampling only affects the compression strategy. Both paths are lossless.
bool LooksLikePhoto(const SkPixmap& pixels) {
  const int width = pixels.width();
  const int height = pixels.height();
  // Look for many small differences between rows. A
  // predominantly flat region, sharp edges or random noise don't qualify.
  int flat = 0;
  int small = 0;
  int medium = 0;
  int distinct = 0;
  std::array<bool, 512> seen{};
  for (int j = 0; j < 16; ++j) {
    const int y = 1 + (height - 1) * (2 * j + 1) / 32;
    for (int i = 0; i < 32; ++i) {
      const int x = 1 + (width - 1) * (2 * i + 1) / 64;
      const uint32_t a = *pixels.addr32(x, y);
      const uint32_t b = *pixels.addr32(x, y - 1);
      int d = 0;
      unsigned bucket = 0;
      for (int shift = 0; shift < 24; shift += 8) {
        const int delta = static_cast<int>((a >> shift) & 255) -
                          static_cast<int>((b >> shift) & 255);
        d = std::max(d, std::abs(delta));
        bucket = (bucket << 3) | (static_cast<unsigned>(delta) & 7);
      }
      flat += d == 0;
      if (d >= 1 && d <= 3) {
        ++small;
        // Three bits per channel distinguish all differences in [-3, 3].
        distinct += !seen[bucket];
        seen[bucket] = true;
      } else if (d > 3 && d <= 12) {
        ++medium;
      }
    }
  }
  // Avoid trial compression on a simple ramp with only a handful of
  // distinct increments. Multi-layer gradients can have many of them.
  return flat <= 224 && small >= 80 && (medium >= 32 || distinct >= 40);
}

// PNG specifies tie order left, up, upper left, and signed intermediate
// differences. The SIMD version only needs the distance to the corner when
// it could win. If c is between a and b, |(max-c)-(c-min)| is |a+b-2c|.
// Outside that interval clamping either gap to zero gives the larger of the
// other two distances, so c still loses, including ties.
uint8_t Paeth(int a, int b, int c) {
  const int pa = std::abs(b - c);
  const int pb = std::abs(a - c);
  const int pc = std::abs(a + b - 2 * c);
  if (pa <= pb && pa <= pc) {
    return static_cast<uint8_t>(a);
  }
  return static_cast<uint8_t>(pb <= pc ? b : c);
}

#if defined(ARCH_CPU_X86_FAMILY) && defined(__clang__)
__m128i Distance(__m128i a, __m128i b) {
  return _mm_sub_epi8(_mm_max_epu8(a, b), _mm_min_epu8(a, b));
}

__m128i Choose(__m128i mask, __m128i yes, __m128i no) {
  return _mm_or_si128(_mm_and_si128(mask, yes), _mm_andnot_si128(mask, no));
}

__m128i Paeth16(__m128i a, __m128i b, __m128i c) {
  const __m128i pa = Distance(b, c);
  const __m128i pb = Distance(a, c);
  const __m128i pc = Distance(_mm_subs_epu8(_mm_max_epu8(a, b), c),
                              _mm_subs_epu8(c, _mm_min_epu8(a, b)));
  const __m128i best = _mm_min_epu8(pa, _mm_min_epu8(pb, pc));
  return Choose(_mm_cmpeq_epi8(best, pa), a,
                Choose(_mm_cmpeq_epi8(best, pb), b, c));
}

template <bool use_paeth>
__attribute__((target("ssse3"))) size_t FilterSSSE3(Row row,
                                                    Row above,
                                                    Row left,
                                                    Row corner,
                                                    base::span<uint8_t> out,
                                                    bool bgra) {
  const __m128i mask = bgra ? _mm_setr_epi8(2, 1, 0, 6, 5, 4, 10, 9, 8, 14, 13,
                                            12, -1, -1, -1, -1)
                            : _mm_setr_epi8(0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13,
                                            14, -1, -1, -1, -1);
  const size_t groups = row.size() / 16;
  // SAFETY: Filter checks the input and output lengths. Each complete
  // group has four 32-bit pixels, and emits exactly twelve RGB bytes.
  UNSAFE_BUFFERS({
    for (size_t i = 0; i < groups; ++i) {
      __m128i value, ref;
      std::memcpy(&value, row.data() + 16 * i, 16);
      std::memcpy(&ref, above.data() + 16 * i, 16);
      if constexpr (use_paeth) {
        __m128i a, c;
        std::memcpy(&a, left.data() + 16 * i, 16);
        std::memcpy(&c, corner.data() + 16 * i, 16);
        ref = Paeth16(a, ref, c);
      }
      const __m128i rgb = _mm_shuffle_epi8(_mm_sub_epi8(value, ref), mask);
      std::memcpy(out.data() + 12 * i, &rgb, 12);
    }
  });
  return groups * 4;
}
#elif defined(ARCH_CPU_ARM64)
uint8x16_t Paeth16(uint8x16_t a, uint8x16_t b, uint8x16_t c) {
  const uint8x16_t pa = vabdq_u8(b, c);
  const uint8x16_t pb = vabdq_u8(a, c);
  const uint8x16_t pc =
      vabdq_u8(vqsubq_u8(vmaxq_u8(a, b), c), vqsubq_u8(c, vminq_u8(a, b)));
  const uint8x16_t best = vminq_u8(pa, vminq_u8(pb, pc));
  return vbslq_u8(vceqq_u8(best, pa), a, vbslq_u8(vceqq_u8(best, pb), b, c));
}
#elif defined(__wasm_simd128__)
// FilterSSSE3 in WebAssembly SIMD, the same arithmetic byte for byte:
// i8x16.swizzle zeroes a lane whose index is out of range, as pshufb does
// for one with its top bit set.
v128_t Distance(v128_t a, v128_t b) {
  return wasm_i8x16_sub(wasm_u8x16_max(a, b), wasm_u8x16_min(a, b));
}

v128_t Paeth16(v128_t a, v128_t b, v128_t c) {
  const v128_t pa = Distance(b, c);
  const v128_t pb = Distance(a, c);
  const v128_t pc = Distance(wasm_u8x16_sub_sat(wasm_u8x16_max(a, b), c),
                             wasm_u8x16_sub_sat(c, wasm_u8x16_min(a, b)));
  const v128_t best = wasm_u8x16_min(pa, wasm_u8x16_min(pb, pc));
  return wasm_v128_bitselect(
      a, wasm_v128_bitselect(b, c, wasm_i8x16_eq(best, pb)),
      wasm_i8x16_eq(best, pa));
}

template <bool use_paeth>
size_t FilterWasm(Row row,
                  Row above,
                  Row left,
                  Row corner,
                  base::span<uint8_t> out,
                  bool bgra) {
  const v128_t mask =
      bgra ? wasm_i8x16_make(2, 1, 0, 6, 5, 4, 10, 9, 8, 14, 13, 12, -1, -1,
                             -1, -1)
           : wasm_i8x16_make(0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, -1, -1,
                             -1, -1);
  const size_t groups = row.size() / 16;
  // SAFETY: Filter checks the input and output lengths. Each complete
  // group has four 32-bit pixels, and emits exactly twelve RGB bytes.
  UNSAFE_BUFFERS({
    for (size_t i = 0; i < groups; ++i) {
      v128_t ref = wasm_v128_load(above.data() + 16 * i);
      if constexpr (use_paeth) {
        ref = Paeth16(wasm_v128_load(left.data() + 16 * i), ref,
                      wasm_v128_load(corner.data() + 16 * i));
      }
      const v128_t rgb = wasm_i8x16_swizzle(
          wasm_i8x16_sub(wasm_v128_load(row.data() + 16 * i), ref), mask);
      std::memcpy(out.data() + 12 * i, &rgb, 12);
    }
  });
  return groups * 4;
}
#endif

template <bool use_paeth>
void Filter(Row row, Row above, base::span<uint8_t> out, bool bgra) {
  const size_t red = bgra ? 2 : 0;
  const size_t blue = 2 - red;
  Row left;
  Row corner;
  if constexpr (use_paeth) {
    // No pixel to the left of the first one. Paeth reduces to Up.
    out[0] = row[red] - above[red];
    out[1] = row[1] - above[1];
    out[2] = row[blue] - above[blue];
    left = row.first(row.size() - 4);
    corner = above.first(above.size() - 4);
    row = row.subspan(4u);
    above = above.subspan(4u);
    out = out.subspan(3u);
  } else if (above.empty()) {
    out[0] = row[red];
    out[1] = row[1];
    out[2] = row[blue];
    above = row.first(row.size() - 4);
    row = row.subspan(4u);
    out = out.subspan(3u);
  }
  const size_t width = row.size() / 4;
  CHECK_EQ(row.size(), above.size());
  CHECK_EQ(width * 3, out.size());
  if constexpr (use_paeth) {
    CHECK_EQ(row.size(), left.size());
    CHECK_EQ(row.size(), corner.size());
  }
  size_t x = 0;
#if defined(ARCH_CPU_X86_FAMILY) && defined(__clang__)
  static const bool has_ssse3 =
      base::CPU::GetInstanceNoAllocation().has_ssse3();
  if (has_ssse3) {
    x = FilterSSSE3<use_paeth>(row, above, left, corner, out, bgra);
  }
#elif defined(ARCH_CPU_ARM64)
  // SAFETY: same size checks as the SSSE3 path. vld4q reads 16 pixels,
  // and vst3q writes 16 RGB triples, both within the complete groups.
  UNSAFE_BUFFERS({
    for (; x + 16 <= width; x += 16) {
      const auto value = vld4q_u8(row.data() + 4 * x);
      auto ref = vld4q_u8(above.data() + 4 * x);
      if constexpr (use_paeth) {
        const auto a = vld4q_u8(left.data() + 4 * x);
        const auto c = vld4q_u8(corner.data() + 4 * x);
        for (int j = 0; j < 3; ++j) {
          ref.val[j] = Paeth16(a.val[j], ref.val[j], c.val[j]);
        }
      }
      uint8x16x3_t rgb;
      rgb.val[0] = vsubq_u8(value.val[red], ref.val[red]);
      rgb.val[1] = vsubq_u8(value.val[1], ref.val[1]);
      rgb.val[2] = vsubq_u8(value.val[blue], ref.val[blue]);
      vst3q_u8(out.data() + 3 * x, rgb);
    }
  });
#elif defined(__wasm_simd128__)
  x = FilterWasm<use_paeth>(row, above, left, corner, out, bgra);
#endif
  for (; x < width; ++x) {
    const auto delta = [&](size_t channel) -> uint8_t {
      const size_t i = 4 * x + channel;
      if constexpr (use_paeth) {
        return row[i] - Paeth(left[i], above[i], corner[i]);
      }
      return row[i] - above[i];
    };
    out[3 * x] = delta(red);
    out[3 * x + 1] = delta(1);
    out[3 * x + 2] = delta(blue);
  }
}

// A deflate block is small enough to replace it with a stored block if
// coding it would expand the data. Run positions fit in sixteen bits.
constexpr size_t kBlock = 65535;
constexpr size_t kEnd = 256;
constexpr size_t kSymbols = 286;
constexpr unsigned kMaxBits = 14;  // Four literals fit in a 56-bit write.
using Counts = std::array<uint32_t, kSymbols>;

struct Code {
  uint16_t bits;
  uint16_t length;
};
using Codes = std::array<Code, kSymbols>;

uint16_t Reverse(unsigned value, unsigned length) {
  unsigned result = 0;
  for (unsigned i = 0; i < length; ++i) {
    result = 2 * result + (value & 1);
    value >>= 1;
  }
  return static_cast<uint16_t>(result);
}

// Build canonical Huffman codes and return their exact bit cost. The leaves
// and internal nodes are two sorted queues. If a rare leaf is too deep,
// increase the minimum weight and rebuild. Equal weights always fit.
unsigned BuildCodes(const Counts& freq, Codes& codes) {
  std::array<uint32_t, kSymbols> symbols;
  size_t n = 0;
  for (unsigned i = 0; i < kSymbols; ++i) {
    if (freq[i]) {
      symbols[n++] = (freq[i] << 9) | i;
    }
  }
  // A nonempty row always contains a literal and the end marker.
  CHECK_GE(n, 2u);
  std::ranges::sort(base::span(symbols).first(n));
  std::array<uint32_t, 2 * kSymbols> weight;
  std::array<uint16_t, 2 * kSymbols> parent;
  const size_t root = 2 * n - 2;
  for (unsigned floor = 1;; floor *= 4) {
    for (size_t i = 0; i < n; ++i) {
      weight[i] = std::max(floor, symbols[i] >> 9);
    }
    size_t leaf = 0;
    size_t node = n;
    for (size_t i = n; i <= root; ++i) {
      auto pop = [&] {
        if (leaf < n && (node == i || weight[leaf] <= weight[node])) {
          return leaf++;
        }
        return node++;
      };
      const size_t a = pop();
      const size_t b = pop();
      parent[a] = parent[b] = static_cast<uint16_t>(i);
      weight[i] = weight[a] + weight[b];
    }
    // Parents have larger indices. Reuse the links for depths.
    unsigned longest = 0;
    parent[root] = 0;
    for (size_t i = root; i > 0; --i) {
      const unsigned depth = 1 + parent[parent[i - 1]];
      parent[i - 1] = static_cast<uint16_t>(depth);
      longest = std::max(longest, depth);
    }
    if (longest <= kMaxBits) {
      break;
    }
  }

  std::array<unsigned, kMaxBits + 1> count{};
  for (size_t i = 0; i < n; ++i) {
    codes[symbols[i] & 511].length = parent[i];
    ++count[parent[i]];
  }
  std::array<unsigned, kMaxBits + 1> next{};
  for (unsigned nbits = 1; nbits <= kMaxBits; ++nbits) {
    next[nbits] = 2 * (next[nbits - 1] + count[nbits - 1]);
  }
  unsigned cost = 0;
  for (size_t i = 0; i < kSymbols; ++i) {
    const unsigned bits = codes[i].length;
    if (bits) {
      codes[i].bits = Reverse(next[bits]++, bits);
      cost += bits * freq[i];
    }
  }
  return cost;
}

// Deflate lengths 3..10 have no extra bits. Each subsequent group of
// four symbols adds one extra bit, with 258 assigned its own symbol.
struct Length {
  unsigned symbol;
  unsigned extra;
  unsigned value;
};

Length EncodeLength(unsigned n) {
  if (n <= 10) {
    return {257 + n - 3, 0, 0};
  }
  if (n == 258) {
    return {285, 0, 0};
  }
  const unsigned value = n - 3;
  const unsigned extra = std::bit_width(value) - 3;
  return {257 + 4 * extra + (value >> extra), extra,
          value & ((1u << extra) - 1)};
}

class BitWriter {
 public:
  explicit BitWriter(base::span<uint8_t> out) : out_(out) {}

  // Writes are LSB-first. At most seven pending bits plus 56 new ones
  // fit in a word. Only whole bytes are consumed, so the next write can
  // overwrite the unused part. TryCompress reserves a final word of slack.
  void Put(uint64_t bits, unsigned count) {
    DCHECK_LE(count, 56u);
    const uint64_t word = pending_ | (bits << used_);
#if defined(__wasm__)
    // One 8-byte store. span::copy_from() is an element loop that a native
    // compiler folds into this and WebAssembly's did not: it was a tenth of
    // a long page's capture there.
    const std::array<uint8_t, 8> bytes = base::U64ToLittleEndian(word);
    const base::span<uint8_t, 8> dst = out_.first<8>();
    // SAFETY: `dst` and `bytes` are both exactly eight bytes.
    UNSAFE_BUFFERS(std::memcpy(dst.data(), bytes.data(), bytes.size()));
#else
    out_.first<8>().copy_from(base::U64ToLittleEndian(word));
#endif
    used_ += count;
    out_ = out_.subspan(used_ / 8);
    pending_ = word >> (used_ & ~7u);
    used_ &= 7;
  }

  void Literals(Row data, const Codes& table) {
    while (data.size() >= 4) {
      const Code a = table[data[0]];
      const Code b = table[data[1]];
      const Code c = table[data[2]];
      const Code d = table[data[3]];
      const uint32_t ab = a.bits | (uint32_t{b.bits} << a.length);
      const uint32_t cd = c.bits | (uint32_t{d.bits} << c.length);
      const unsigned length = a.length + b.length;
      Put(ab | (uint64_t{cd} << length), length + c.length + d.length);
      data = data.subspan(4u);
    }
    for (uint8_t value : data) {
      Put(table[value].bits, table[value].length);
    }
  }

  void Stored(Row data) {
    Put(0, 3);  // Non-final stored block.
    if (used_) {
      Put(0, 8 - used_);
    }
    const uint32_t len = static_cast<uint32_t>(data.size());
    Put(len | (~len << 16), 32);
    out_.take_first(data.size()).copy_from(data);
  }

  size_t remaining() const { return out_.size(); }

 private:
  base::span<uint8_t> out_;
  uint64_t pending_ = 0;
  unsigned used_ = 0;
};

struct Run {
  uint16_t pos;
  uint16_t length;
};

struct Scratch {
  std::array<uint8_t, kBlock> rows;
  std::array<Run, kBlock / 4> runs;
};

// The first four bytes are known to equal the preceding byte.
size_t RepeatLength(Row data, uint8_t value) {
  const uint64_t repeated = value * 0x0101010101010101ULL;
  size_t n = 4;
  while (n + 8 <= data.size()) {
    const uint64_t diff =
        base::U64FromLittleEndian(data.subspan(n).first<8>()) ^ repeated;
    if (diff) {
      return n + std::countr_zero(diff) / 8;
    }
    n += 8;
  }
  while (n < data.size() && data[n] == value) {
    ++n;
  }
  return n;
}

void BeginCodes(BitWriter& writer, const Codes& codes, unsigned distance) {
  // Non-final dynamic block. 286 literal/length codes, one used distance
  // and all 19 code-length symbols. The three repeat symbols (16..18)
  // are unused. Values 0..15 each have a fixed four-bit canonical code.
  writer.Put(4 | (29 << 3) | (distance << 8) | (15 << 13), 17);
  writer.Put(0, 9);
  writer.Put(0x924924924924ULL, 48);  // Sixteen three-bit lengths of four.
  for (Code code : codes) {
    writer.Put(Reverse(code.length, 4), 4);
  }
  for (unsigned i = 0; i < distance; ++i) {
    writer.Put(0, 4);
  }
  writer.Put(Reverse(1, 4), 4);  // The only distance has one-bit code 0.
}

// Use only distance-one matches. Check groups of four and defer emitting
// literals until the second pass. A second set of counters breaks dependency
// chains for adjacent equal bytes, which are common after filtering RGB.
void WriteBlock(Row data, Scratch& scratch, BitWriter& writer) {
  Counts counts{};
  std::array<uint32_t, 256> second{};
  size_t runs = 0;
  unsigned extra = 0;
  ++counts[data[0]];
  size_t i = 1;
  while (i + 4 <= data.size()) {
    const auto rest = data.subspan(i);
    const uint8_t prev = data[i - 1];
    if (base::U32FromLittleEndian(rest.first<4>()) == prev * 0x01010101u) {
      size_t left = RepeatLength(rest, prev);
      while (left >= 4) {
        const auto n = static_cast<uint16_t>(std::min(left, size_t{258}));
        const auto length = EncodeLength(n);
        ++counts[length.symbol];
        extra += length.extra + 1;  // One distance bit.
        scratch.runs[runs++] = {static_cast<uint16_t>(i), n};
        i += n;
        left -= n;
      }
    } else {
      ++counts[rest[0]];
      ++second[rest[1]];
      ++counts[rest[2]];
      ++second[rest[3]];
      i += 4;
    }
  }
  for (uint8_t value : data.subspan(i)) {
    ++counts[value];
  }
  for (size_t j = 0; j < second.size(); ++j) {
    counts[j] += second[j];
  }
  counts[kEnd] = 1;

  Codes codes{};
  constexpr unsigned kHeaderBits = 17 + 19 * 3 + (kSymbols + 1) * 4;
  if (BuildCodes(counts, codes) + extra + kHeaderBits >= data.size() * 8) {
    writer.Stored(data);
    return;
  }

  BeginCodes(writer, codes, 0);

  size_t start = 0;
  for (const Run run : base::span(scratch.runs).first(runs)) {
    writer.Literals(data.subspan(start, run.pos - start), codes);
    const auto length = EncodeLength(run.length);
    const Code code = codes[length.symbol];
    writer.Put(code.bits | (length.value << code.length),
               code.length + length.extra + 1);
    start = run.pos + run.length;
  }
  writer.Literals(data.subspan(start), codes);
  writer.Put(codes[kEnd].bits, codes[kEnd].length);
}

// A byte-aligned prefix. The caller can append independent deflate blocks
// or refer back to the uncompressed bytes in the prefix.
size_t DeflatePrefix(base::span<uint8_t> input, base::span<uint8_t> output) {
  z_stream stream{};
  if (deflateInit2(&stream, 1, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) !=
      Z_OK) {
    return 0;
  }
  stream.next_in = input.data();
  stream.avail_in = static_cast<uInt>(input.size());
  stream.next_out = output.data();
  stream.avail_out = static_cast<uInt>(output.size());
  const int result = deflate(&stream, Z_SYNC_FLUSH);
  const bool complete = stream.avail_in == 0 && stream.avail_out > 0;
  const size_t size = stream.total_out;
  deflateEnd(&stream);
  return complete && result == Z_OK ? size : 0;
}

// Check all pixels, including the last partial cycle. Horizontally shaded
// backgrounds can have eight distinct rows because of ordered dithering.
int Period(const SkPixmap& pixels, size_t stride, size_t step) {
  if (pixels.rowBytes() != stride) {
    return 0;
  }
  // SAFETY: this pixmap is a validated tightly packed strip.
  const auto raw = UNSAFE_BUFFERS(Row(
      static_cast<const uint8_t*>(pixels.addr()), pixels.computeByteSize()));
  // Find a candidate on the first few rows, then verify every remaining
  // byte once. This bounds rescans of white space above a line of text.
  constexpr int kMaxPeriod = 8;
  const size_t probe = kMaxPeriod * stride;
  for (int n = 1; n <= kMaxPeriod && n * step <= 32768; ++n) {
    const size_t gap = static_cast<size_t>(n) * stride;
    if (raw.first(probe) == raw.subspan(gap, probe)) {
      const auto rest = raw.subspan(gap + probe);
      return rest == raw.subspan(probe, rest.size()) ? n : 0;
    }
  }
  return 0;
}

// Describe the remainder as repeated distance-one zero runs for Up rows,
// or as copies of the first complete cycle within the 32 KiB window.
void CopyRows(BitWriter& writer, size_t step, size_t period, size_t rows) {
  const bool same = period == 1;
  const unsigned distance = static_cast<unsigned>(same ? 1 : period * step);
  const unsigned d = distance - 1;
  const unsigned extra = d < 4 ? 0 : std::bit_width(d) - 2;
  const unsigned symbol = 2 * extra + (d >> extra);
  const unsigned value = d & ((1u << extra) - 1);
  // An Up scanline starts with filter 2 and a literal zero. All remaining
  // bytes can be copied from that zero. Other cycles use one continuous copy.
  const size_t size = same ? step - 2 : rows * step;
  size_t full = size / 258;
  unsigned tail = static_cast<unsigned>(size % 258);
  // The smallest match is three bytes. Borrow from the preceding match
  // if necessary. Every eligible row has more than 258 bytes.
  const bool split = tail == 1 || tail == 2;
  if (split) {
    --full;
    tail += 3;
  }
  Counts freq{};
  if (same) {
    freq[0] = freq[2] = 1;
  }
  freq[kEnd] = 1;
  freq[285] = static_cast<uint32_t>(full);
  if (split) {
    ++freq[EncodeLength(255).symbol];
  }
  if (tail) {
    ++freq[EncodeLength(tail).symbol];
  }
  Codes codes{};
  BuildCodes(freq, codes);
  BeginCodes(writer, codes, symbol);

  const auto copy = [&](unsigned len) {
    const auto l = EncodeLength(len);
    const Code code = codes[l.symbol];
    const unsigned bits = code.length + l.extra + 1;
    writer.Put(code.bits | (uint64_t{l.value} << code.length) |
                   (uint64_t{value} << bits),
               bits + extra);
  };
  const size_t lines = same ? rows : 1;
  for (size_t line = 0; line < lines; ++line) {
    if (same) {
      writer.Put(codes[2].bits, codes[2].length);
      writer.Put(codes[0].bits, codes[0].length);
    }
    for (size_t j = 0; j < full; ++j) {
      copy(258);
    }
    if (split) {
      copy(255);
    }
    if (tail) {
      copy(tail);
    }
  }
  writer.Put(codes[kEnd].bits, codes[kEnd].length);
}

std::optional<Strip> Repeated(const SkPixmap& pixels,
                              size_t stride,
                              size_t step,
                              size_t period,
                              bool opaque,
                              bool bgra) {
  const size_t height = static_cast<size_t>(pixels.height());
  const size_t first = step * period;
  auto data = base::HeapArray<uint8_t>::Uninit(first);
  auto rgba = base::HeapArray<uint8_t>::Uninit(opaque ? 0 : stride);
  for (size_t y = 0; y < period; ++y) {
    auto line = data.subspan(step * y, step);
    line[0] = 1;
    if (opaque) {
      // SAFETY: Period validated the byte layout of this complete cycle.
      const Row row = UNSAFE_BUFFERS(
          Row(static_cast<const uint8_t*>(pixels.addr(0, static_cast<int>(y))),
              stride));
      FilterRgb(row, {}, line.subspan(1u), bgra);
    } else {
      // Use Skia's normal unpremultiplication for the first cycle. Period
      // compared all four input channels before permitting any copies.
      const auto info = SkImageInfo::Make(pixels.width(), 1,
                                          kRGBA_8888_SkColorType,
                                          kUnpremul_SkAlphaType);
      if (!pixels.readPixels(info, rgba.data(), stride, 0, static_cast<int>(y))) {
        return std::nullopt;
      }
      FilterRgba(rgba.as_span(), {}, line.subspan(1u));
    }
  }
  // Allow 64 bytes beyond the first cycle and space for the dynamic
  // header, flush and writer slack. Add at most two trailing matches
  // and two literals per row, plus five bytes per full match.
  const size_t capacity = first + 512 + 16 * height + 5 * (height * step / 258);
  auto chunk = base::HeapArray<uint8_t>::Uninit(capacity + kFramingBytes);
  // Compress one complete cycle. If it is already tiny, zlib exploits
  // short horizontal repeats better than a long distance copy.
  auto payload = chunk.subspan(8u, capacity);
  const size_t size = DeflatePrefix(data.as_span(), payload);
  if (!size || (period > 1 && size * 20 < first) || size > first + 64) {
    return std::nullopt;
  }
  BitWriter writer(payload.subspan(size));
  CopyRows(writer, step, period, height - period);
  writer.Stored({});
  const size_t used = capacity - writer.remaining();
  const uLong initial = adler32(0L, Z_NULL, 0);
  uLong checksum = adler32(initial, data.data(), static_cast<uInt>(first));
  uLong cycle = checksum;
  if (period == 1) {
    std::ranges::fill(data, 0);
    data[0] = 2;
    cycle = adler32(initial, data.data(), static_cast<uInt>(first));
  }
  size_t left = step * height - first;
  while (left >= first) {
    checksum = adler32_combine(checksum, cycle, static_cast<z_off_t>(first));
    left -= first;
  }
  checksum = adler32(checksum, data.data(), static_cast<uInt>(left));
  return Strip{std::move(chunk).take_first(used + kFramingBytes),
               static_cast<uint32_t>(checksum)};
}

}  // namespace

void FilterRgb(Row row, Row above, base::span<uint8_t> out, bool bgra) {
  Filter<false>(row, above, out, bgra);
}

void FilterRgba(Row row, Row above, base::span<uint8_t> out) {
  // Sub (the first row) is Up with the reference shifted by one pixel.
  if (above.empty()) {
    out.first(4u).copy_from(row.first(4u));
    above = row.first(row.size() - 4);
    row = row.subspan(4u);
    out = out.subspan(4u);
  }
  for (size_t i = 0; i < row.size(); ++i) {
    out[i] = static_cast<uint8_t>(row[i] - above[i]);
  }
}

std::optional<Strip> TryCompress(const SkPixmap& pixels, bool opaque) {
  const int width = pixels.width();
  const int height = pixels.height();
  if (width < 128 || width > 8192 || height < 32 || height > 2048 ||
      width * height < 80 * 1024 || width * height > 2 * 1024 * 1024) {
    return std::nullopt;
  }

  const bool bgra = pixels.colorType() == kBGRA_8888_SkColorType;
  const size_t stride = static_cast<size_t>(pixels.width()) * 4;
  const size_t step = static_cast<size_t>(width) * (opaque ? 3 : 4) + 1;
  const int period = Period(pixels, stride, step);
  if (period) {
    return Repeated(pixels, stride, step, static_cast<size_t>(period), opaque,
                    bgra);
  }
  if (!opaque || !LooksLikePhoto(pixels)) {
    return std::nullopt;
  }
  const int rows = static_cast<int>(kBlock / step);
  const int probe = std::max(2, static_cast<int>((16u << 10) / step));
  const size_t blocks =
      1 + static_cast<size_t>((height - probe + rows - 1) / rows);
  // Even at bit offset seven, a stored block needs at most six bytes
  // besides its payload. Include the empty flush block and writer slack.
  const size_t capacity =
      step * static_cast<size_t>(height) + (blocks + 1) * 6 + 8;
  auto chunk = base::HeapArray<uint8_t>::Uninit(capacity + kFramingBytes);
  auto payload = chunk.subspan(8u, capacity);
  auto scratch = std::make_unique_for_overwrite<Scratch>();
  auto filter = [&](int top, int count, bool paeth) {
    auto data =
        base::span(scratch->rows).first(step * static_cast<size_t>(count));
    auto remaining = data;
    for (int y = top; y < top + count; ++y) {
      // SAFETY: the caller validated the pixmap. Each row contains width
      // 32-bit pixels and stays alive for this strip.
      const Row row = UNSAFE_BUFFERS(
          Row(static_cast<const uint8_t*>(pixels.addr(0, y)), stride));
      Row above;
      if (y > 0) {
        above = UNSAFE_BUFFERS(
            Row(static_cast<const uint8_t*>(pixels.addr(0, y - 1)), stride));
      }
      auto line = remaining.take_first(step);
      auto rgb = line.subspan(1u);
      if (y > 0 && paeth) {
        line[0] = 4;
        Filter<true>(row, above, rgb, bgra);
      } else {
        line[0] = y == 0 ? 1 : 2;
        FilterRgb(row, above, rgb, bgra);
      }
    }
    return data;
  };

  // An image made of tiles can look just like a photograph. Compare a
  // short prefix to zlib using its normal Sub/Up filters. If our first
  // block wins, reuse it and continue with the remaining rows.
  const size_t reference = DeflatePrefix(filter(0, probe, false), payload);
  if (reference == 0) {
    return std::nullopt;
  }
  BitWriter writer(payload);
  uLong adler = adler32(0L, Z_NULL, 0);
  for (int top = 0; top < height;) {
    const int count = top == 0 ? probe : std::min(height - top, rows);
    auto data = filter(top, count, true);
    WriteBlock(data, *scratch, writer);
    if (top == 0) {
      // If zlib already fits the prefix into 30% of its input, a small
      // lead can disappear when smoother rows follow. In that case
      // require a 10% margin before switching the rest of the strip.
      const size_t margin =
          reference * 10 < data.size() * 3 ? reference / 10 : 0;
      if (capacity - writer.remaining() + 6 + margin >= reference) {
        return std::nullopt;
      }
    }
    adler = adler32(adler, data.data(), static_cast<uInt>(data.size()));
    top += count;
  }
  writer.Stored({});  // Z_SYNC_FLUSH boundary before the next strip.
  const size_t used = capacity - writer.remaining();
  return Strip{std::move(chunk).take_first(used + kFramingBytes),
               static_cast<uint32_t>(adler)};
}

}  // namespace shot::png

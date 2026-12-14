// Copyright 2026 The Shot Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "shot/shot_image_stream.h"

#include <setjmp.h>
#include <stdio.h>  // jpeglib.h needs FILE.

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <map>
#include <numeric>
#include <optional>
#include <string_view>
#include <utility>

#include "base/check_op.h"
#include "base/compiler_specific.h"
#include "base/containers/flat_map.h"
#include "base/containers/heap_array.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/logging.h"
#include "base/memory/ptr_util.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/ref_counted_memory.h"
#include "base/no_destructor.h"
#include "base/memory/raw_ref.h"
#include "base/strings/string_number_conversions.h"
#include "base/synchronization/condition_variable.h"
#include "base/synchronization/lock.h"
#include "base/system/sys_info.h"
#include "base/task/task_traits.h"
#include "base/task/thread_pool.h"
#include "base/thread_annotations.h"
#include "base/threading/simple_thread.h"
#include "cc/paint/decoded_draw_image.h"
#include "build/build_config.h"
#include "cc/paint/discardable_image_map.h"
#include "cc/paint/display_item_list.h"
#include "cc/paint/draw_image.h"
#include "cc/paint/draw_looper.h"
#include "cc/paint/image_provider.h"
#include "cc/paint/paint_filter.h"
#include "cc/paint/paint_flags.h"
#include "cc/paint/paint_image.h"
#include "cc/paint/paint_op.h"
#include "cc/paint/paint_op_buffer.h"
#include "cc/paint/paint_op_buffer_iterator.h"
#include "cc/paint/paint_record.h"
#include "cc/paint/paint_shader.h"
#include "crypto/hash.h"
#include "partition_alloc/page_allocator.h"
#include "partition_alloc/page_allocator_constants.h"
#include "shot/shot_bytes.h"
#include "shot/shot_png.h"
#include "shot/shot_renderer.h"
#include "shot/shot_request.h"
#include "third_party/libwebp/src/src/dec/output_rows.h"
#include "third_party/libwebp/src/src/enc/picture_csp_enc.h"
#include "third_party/libwebp/src/src/webp/demux.h"
#include "third_party/libwebp/src/src/webp/encode.h"
#include "third_party/skia/include/codec/SkCodec.h"
#include "third_party/skia/include/codec/SkJpegDecoder.h"
#include "third_party/skia/include/codec/SkPngRustDecoder.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkData.h"
#include "third_party/skia/include/core/SkImage.h"
#include "third_party/skia/include/core/SkImageInfo.h"
#include "third_party/skia/include/core/SkMatrix.h"
#include "third_party/skia/include/core/SkPaint.h"
#include "third_party/skia/include/core/SkPixmap.h"
#include "third_party/skia/include/core/SkRegion.h"
#include "third_party/skia/include/core/SkSamplingOptions.h"
#include "third_party/skia/include/core/SkStream.h"
#include "third_party/skia/include/core/SkSurface.h"
#include "third_party/skia/include/encode/SkEncoder.h"
#include "third_party/skia/include/utils/SkNoDrawCanvas.h"
#include "third_party/skia/src/core/SkRasterPipeline.h"
#include "third_party/skia/src/core/SkRasterPipelineOpList.h"
#include "third_party/zlib/zlib.h"

extern "C" {
#include "jpeglib.h"
#include "jrows.h"
}

namespace shot {

// An independent PNG run is a function of its row geometry, alpha mode and
// freshly rendered N32 pixels. Keep compressed bytes only, never a page or
// a resource. Workers read the last completed image while the writer builds
// a separate list in row order.
struct ImageBuffers::BlockHistory {
  using Sample = uint64_t;
  using Digest = std::array<uint8_t, crypto::hash::kSha256Size>;
  struct Strip {
    int top = 0;
    int rows = 0;
    Sample sample{};
    std::optional<Digest> pixels;
    uint32_t adler = 0;
    scoped_refptr<const base::RefCountedBytes> compressed;
  };
  int width = 0;
  bool opaque = false;
  std::optional<int> jpeg_quality;
  std::vector<Strip> strips;
};

struct ImageBuffers::WebpHistory {
  using Digest = std::array<uint8_t, crypto::hash::kSha256Size>;
  struct Sample {
    int width;
    int height;
    int quality;
    bool alpha;
    uint64_t value;
    bool operator==(const Sample&) const = default;
  };
  std::optional<Sample> sample;
  std::optional<Digest> digest;
  std::vector<uint8_t> encoded;
};

// Remember only a downscaled raster, never an encoded source or a generator.
// For most images the first capture keeps only the dimensions and length.
// Only likely repeats and expensive reductions compete for the pixel budget.
struct ImageBuffers::ThumbnailHistory {
  static constexpr size_t kMaxBytes = 1u << 20;
  static constexpr size_t kMaxEntries = 32;

  struct Key {
    SkImageInfo source;
    SkISize decode_size;
    SkISize target;
    size_t length;
    std::optional<std::array<uint8_t, crypto::hash::kSha256Size>> digest;
    bool operator==(const Key&) const = default;
  };
  struct Item {
    Key key;
    sk_sp<SkImage> image;
    size_t bytes;
    double priority;
  };
  // A first-come budget favours cheap decodes: they finish before the
  // expensive ones. Keep the most decode time saved per byte instead. Count
  // metadata-only candidates too so the next capture hashes only the winners.
  void Consider(Key key,
                const sk_sp<SkImage>& image,
                size_t bytes,
                double priority) {
    auto pos = std::ranges::find_if(items, [&](const Item& item) {
      return priority > item.priority;
    });
    const bool verified = key.digest.has_value();
    items.insert(pos, {std::move(key), verified ? image : nullptr, bytes,
                       priority});
    size_t remaining = kMaxBytes;
    std::erase_if(items, [&](const Item& item) {
      if (item.bytes > remaining) {
        return true;
      }
      remaining -= item.bytes;
      return false;
    });
    if (items.size() > kMaxEntries) {
      items.pop_back();
    }
  }
  std::vector<Item> items;
};

ImageBuffers::ImageBuffers() = default;
ImageBuffers::~ImageBuffers() = default;

void ImageBuffers::Release(bool keep_idle_thumbnails) {
  bitmap.reset();
  std::vector<SkBitmap>().swap(scratch);
  blocks.reset();
  webp.reset();
  if (!keep_idle_thumbnails || !thumbnails) {
    thumbnails.reset();
    return;
  }
  // A quiet spell often separates two cards using the same photos. Keep
  // only reductions whose decode cost warrants it. Drop the
  // originals, metadata-only candidates and all encoded output immediately.
  constexpr double kMinDecodeUs = base::Milliseconds(16).InMicrosecondsF();
  size_t remaining = ThumbnailHistory::kMaxBytes / 2;
  std::erase_if(thumbnails->items, [&](const ThumbnailHistory::Item& item) {
    if (!item.image || item.bytes > remaining ||
        item.priority * static_cast<double>(item.bytes) < kMinDecodeUs) {
      return true;
    }
    remaining -= item.bytes;
    return false;
  });
  if (thumbnails->items.empty()) {
    thumbnails.reset();
  }
}

namespace {

// The least rows per strip. Even, because WebP's chroma planes are sampled
// 2x2 and a band handed to libwebp has to start on an even row to convert the
// same way a whole picture would. Small, because a strip is the unit of memory
// in flight: at 1440 pixels wide one strip is 0.7 MB. A page whose effects
// read far around what they write gets taller strips -- see StripRowsFor.
//
// Small also because a strip is the unit of balance. The threads take strips
// from a queue, and a queue of three strips over three threads can only give
// each one strip: a 1280x720 page whose content sits in its middle rows had
// one thread working 9 ms and two idle after 4, so the page took 9. At 128
// rows the same page is six strips, the heavy ones are shared out, and it
// takes 6 ms; simple pages halve their raster the same way. 64 rows measured
// no better than 128 and costs more margin rows on pages that need them.
// SHOT_STRIP_ROWS moves the floor, for measuring that again.
constexpr int kStripRows = 128;

// The most rows a strip may have, and the most memory it may hold. The first
// bounds what a wide margin can ask for; the second bounds what that costs on
// a wide page, where a row is expensive and the overdraw is accepted instead.
constexpr int kMaxStripRows = 2048;
constexpr int64_t kMaxStripBytes = 32 << 20;

// Skia's ordered dither repeats on both device axes at this interval.
constexpr int kDitherPeriod = 8;

// The most rows a strip is rastered outside itself, for a document with
// effects that read around the pixel they write -- blurs, drop shadows,
// backdrop filters.
//
// How many rows are actually needed is a property of the page, not a number
// to pick: it is how far the widest effect in the paint reaches, which the
// filters and the loopers will say when asked, and ReadAroundExtent asks
// them. This is only the ceiling on the answer.
//
// It used to be the answer. 128 rows was verified against a single-surface
// raster on a page of 360 backdrop-filter cards, where the two differ by at
// most 5 of 255 in any channel with the differing rows spread through the
// image -- but that page's filters read about 20 pixels. A page with
// `filter: blur(300px)` reads three sigma, or 450 rows, and rasters with a
// difference that starts exactly at a strip boundary, which is what a margin
// that is too small looks like.
//
// A ceiling is still needed because a margin is rows rastered twice, and
// because a filter can report an unbounded reach. Exceeding it is not a
// crash, it is a seam: a page whose effects read further than this rasters
// the way every page did before. What a large margin costs is rows rastered
// twice, and StripRowsFor answers it with taller strips, so that the rows a
// strip repeats stay a fraction of the rows it keeps.
// SHOT_STRIP_MARGIN moves the ceiling, which is how a suspected seam is
// confirmed: raise it and see whether the difference goes away.
constexpr int kMaxStripMargin = 1024;

// An image up to this many pixels is a small capture -- see
// ImageStream::IsSmall. Its backing bitmap, when needed, is kept and reused,
// its raster threads keep their strip surfaces, and its decoded images stay
// until the last strip is encoded.
constexpr int64_t kSmallCapturePixels = 4 * 1000 * 1000;

// An image up to this many pixels is rastered as one strip, on the calling
// thread: one strip through one canvas reproduces the single-surface raster
// byte for byte, and below this the strips cost more to hand out than they
// save. Larger images normally use multiple raster threads. A small capture
// with a backdrop filter also avoids replaying layers into several surfaces.
constexpr int64_t kStripRasterPixels = 500 * 1000;

// The largest strip surface a raster thread keeps from one small capture to
// the next. Below it the surface is faulted in once and reused; above it,
// which takes a margin of hundreds of rows, it is made for the capture and
// freed with it, as it always was.
constexpr size_t kRetainedScratchBytes = 2u << 20;

// What the strips in flight may hold between them: committed rows plus the
// raster threads' own margin surfaces. Sets the thread count on a wide page.
//
// 32 MB, which is where the curve turns. On a 1440-wide page a strip is
// 1.5 MB, so this allows ten threads. Measured on a 46,000 px page of
// photographs, peak private bytes and wall clock against this number:
//
//   12 MB   83 MB  2322 ms      32 MB   96 MB  2156 ms
//   16 MB   81 MB  2427 ms      48 MB  104 MB  2223 ms
//   24 MB   92 MB  2253 ms
//
// Below 32 the threads run out before the work does and it costs time for
// nothing; above it the extra threads buy no wall clock and each one brings
// its own concurrent decode. SHOT_STRIP_BUDGET_MB moves it either way.
constexpr int64_t kDefaultStripBudgetMb = 32;

// The threads the budget may not take away. It was measured on a page whose
// rows are 5.8 KB; a card at scale 8 has rows of 25 KB, and there one
// thread's strip and margin surface alone exceed the budget, which as written
// rastered 23 megapixels on one core -- 80 ms, against 50 ms for the
// whole-bitmap raster this replaced, and 15 strips of 256 rows each with 480
// rows of margin, so three times the image. Four threads' worth of strips in
// flight on that page is about 170 MB, still under the 220 MB the whole
// bitmap and its strip surfaces cost; the memory bound that pays is the one
// on a tall page, and a tall page's rows are cheap.
constexpr int kMinRasterThreads = 4;

int EnvInt(const char* name, int fallback) {
  const char* value = std::getenv(name);
  if (!value || !*value) {
    return fallback;
  }
  int parsed = 0;
  return base::StringToInt(value, &parsed) ? parsed : fallback;
}

// Rows per strip for a page whose effects read `margin` rows around what they
// write. The margin is rastered by both strips it borders, so a strip has to
// be tall enough that the rows it repeats are a fraction of the rows it
// keeps: twice the margin, which holds the overdraw to twice the image. On a
// page so wide that such a strip would exceed kMaxStripBytes the overdraw is
// accepted instead, because a strip larger than the budget is the thing the
// budget exists to prevent. Even, for WebP's chroma rows.
int StripRowsFor(int margin, size_t row_bytes, bool reads_back) {
  // Even, for WebP's chroma planes -- see kStripRows.
  const int64_t floor_rows =
      std::max(8, EnvInt("SHOT_STRIP_ROWS", kStripRows)) & ~1;
  const int64_t by_memory = std::max<int64_t>(
      floor_rows,
      (kMaxStripBytes / static_cast<int64_t>(std::max<size_t>(1, row_bytes))) &
          ~int64_t{1});
  // Replaying the layers behind a backdrop is especially expensive. Aim
  // for at most half a strip of overdraw there, within the same byte cap.
  const int64_t wanted = std::max<int64_t>(
      floor_rows, (reads_back ? 4 : 2) * static_cast<int64_t>(margin));
  return static_cast<int>(
      std::min<int64_t>({wanted, by_memory, int64_t{kMaxStripRows}}));
}

// The levers that were put in to save memory, each behind its own switch so
// that its cost in wall-clock time can be measured on its own rather than
// argued about. All default on, because all of them measured free or better;
// the ones that measured expensive are off by default instead (see
// ParkImagesEnabled and SHOT_STRIP_BUDGET_MB).
bool StreamPngEnabled() {
  static const bool enabled = EnvInt("SHOT_STREAM_PNG", 1) != 0;
  return enabled;
}
bool DiscardEncodedEnabled() {
  static const bool enabled = EnvInt("SHOT_DISCARD_ENCODED", 1) != 0;
  return enabled;
}

// Mirrors the same-named helper in shot_renderer.cc: profiling logs from this
// translation unit are gated on SHOT_PROFILE (and --verbose lets LOG(INFO)
// through). Kept file-local because the renderer's is in its anonymous
// namespace and not exported.
bool ProfileEnabled() {
  static const bool enabled = EnvInt("SHOT_PROFILE", 0) != 0;
  return enabled;
}

// A bitmap that exists as address space. The whole image is reserved so that
// an encoder can walk it as one pixmap, but a row is only backed by memory
// between the moment it is about to be rastered and the moment the encoder is
// done with it. Rows are committed and released from the top down, so the
// committed rows are always one contiguous window.
class WindowedBitmap {
 public:
  // Block encoders need the dimensions before they need any pixels. A slice
  // rastered into padded strip surfaces can supply those pixels directly.
  static std::unique_ptr<WindowedBitmap> Describe(const SkImageInfo& info) {
    return base::WrapUnique(
        new WindowedBitmap(info, 0, 0, info.minRowBytes()));
  }

  static std::unique_ptr<WindowedBitmap> Create(const SkImageInfo& info,
                                              SkBitmap* reusable) {
    if (reusable && ImageStream::IsSmall(info.width(), info.height())) {
      if (reusable->info() != info || !reusable->getPixels()) {
        reusable->reset();
        if (!reusable->tryAllocPixels(info)) {
          return nullptr;
        }
      }
      return base::WrapUnique(new WindowedBitmap(*reusable));
    }
    if (reusable) {
      reusable->reset();
    }
    const size_t row_bytes = info.minRowBytes();
    const size_t bytes = row_bytes * static_cast<size_t>(info.height());
    const size_t granularity =
        partition_alloc::internal::PageAllocationGranularity();
    const size_t reserved =
        (bytes + granularity - 1) / granularity * granularity;
    const uintptr_t base = partition_alloc::AllocPages(
        reserved, granularity,
        partition_alloc::PageAccessibilityConfiguration(
            partition_alloc::PageAccessibilityConfiguration::kInaccessible),
        partition_alloc::PageTag::kChromium);
    if (!base) {
      return nullptr;
    }
    return base::WrapUnique(
        new WindowedBitmap(info, base, reserved, row_bytes));
  }

  WindowedBitmap(const WindowedBitmap&) = delete;
  WindowedBitmap& operator=(const WindowedBitmap&) = delete;

  ~WindowedBitmap() {
    if (base_) {
      partition_alloc::FreePages(base_, reserved_);
    }
  }

  const SkPixmap& pixmap() const { return pixmap_; }

  // Whether the rows are the caller's kept bitmap rather than a window: all
  // of them resident, none of them ever released.
  bool retained() const { return retained_.getPixels() != nullptr; }

  // Backs rows [first, end) with memory. Pages already committed stay as they
  // are; new ones come back zeroed on every platform this runs on.
  [[nodiscard]] bool CommitRows(int first, int end) {
    if (retained_.getPixels()) {
      return true;
    }
    const size_t lo = (static_cast<size_t>(first) * row_bytes_) / page_;
    const size_t hi =
        (static_cast<size_t>(end) * row_bytes_ + page_ - 1) / page_;
    if (!has_window_) {
      lo_ = hi_ = lo;
      has_window_ = true;
    }
    if (hi > hi_) {
      const size_t from = std::max(hi_, lo);
      if (!partition_alloc::TryRecommitSystemPages(
              base_ + from * page_, (hi - from) * page_,
              partition_alloc::PageAccessibilityConfiguration(
                  partition_alloc::PageAccessibilityConfiguration::kReadWrite),
              partition_alloc::PageAccessibilityDisposition::kRequireUpdate)) {
        return false;
      }
      hi_ = hi;
      peak_bytes_ = std::max(peak_bytes_, (hi_ - lo_) * page_);
    }
    return true;
  }

  // Gives the pages holding only rows above `end` back to the system.
  void ReleaseRows(int end) {
    if (retained_.getPixels()) {
      return;
    }
    const size_t page_end = (static_cast<size_t>(end) * row_bytes_) / page_;
    if (has_window_ && page_end > lo_) {
      partition_alloc::DecommitSystemPages(
          base_ + lo_ * page_, (std::min(page_end, hi_) - lo_) * page_,
          partition_alloc::PageAccessibilityDisposition::kAllowKeepForPerf);
      lo_ = std::min(page_end, hi_);
    }
  }

  size_t peak_bytes() const { return peak_bytes_; }

 private:
  explicit WindowedBitmap(const SkBitmap& retained)
      : row_bytes_(retained.rowBytes()),
        pixmap_(retained.pixmap()),
        retained_(retained),
        peak_bytes_(retained.computeByteSize()) {}

  WindowedBitmap(const SkImageInfo& info,
                 uintptr_t base,
                 size_t reserved,
                 size_t row_bytes)
      : base_(base),
        reserved_(reserved),
        row_bytes_(row_bytes),
        page_(partition_alloc::internal::SystemPageSize()),
        pixmap_(info, reinterpret_cast<void*>(base), row_bytes) {}

  const uintptr_t base_ = 0;
  const size_t reserved_ = 0;
  const size_t row_bytes_;
  const size_t page_ = 0;
  SkPixmap pixmap_;
  SkBitmap retained_;
  bool has_window_ = false;
  size_t lo_ = 0;
  size_t hi_ = 0;
  size_t peak_bytes_ = 0;
};

// An SkWStream onto a Bytes::Writer, so that skia's encoders produce what
// the capture returns without a copy at the end.
class BytesStream final : public SkWStream {
 public:
  BytesStream(size_t capacity, base::File file)
      : writer_(capacity, std::move(file)) {}
  bool write(const void* buffer, size_t size) override {
    // SAFETY: SkWStream's contract is that `buffer` holds `size` bytes.
    return writer_.Append(
        UNSAFE_BUFFERS(base::span(static_cast<const uint8_t*>(buffer), size)));
  }
  size_t bytesWritten() const override { return writer_.size(); }
  base::expected<Bytes, std::string> Take() { return writer_.Finish(); }

 private:
  Bytes::Writer writer_;
};

// The most an encoded image of this pixmap can be: a PNG of incompressible
// pixels is the pixels plus a filter byte a row and a little framing, and
// nothing else this produces comes close.
size_t EncodedCapacity(const SkPixmap& whole) {
  const size_t raw = whole.info().computeMinByteSize();
  return raw + raw / 32 + static_cast<size_t>(whole.height()) + (1 << 20);
}

// A run of rows encoded on their own, by an encoder that can do that (see
// RowEncoder::EncodeBlock). Opaque to everything but the encoder that made
// it.
class EncodedBlock {
 public:
  virtual ~EncodedBlock() = default;
};

// SHA-256 over a lossless description of the raster. The first row is
// literal. Every gap between literal runs copies bytes exactly one row back,
// checked by a full byte comparison. This works even across a row boundary:
// the source of every copied byte precedes it in the reconstructed stream.
// A plane always starts with a nonempty literal run at offset zero.
void HashPlane(crypto::hash::Hasher& hash,
               base::span<const uint8_t> bytes,
               size_t stride) {
  constexpr size_t kChunk = 256;
  DCHECK_GT(stride, 0u);
  DCHECK_LE(stride, bytes.size());
  size_t start = 0;
  auto append = [&](size_t end) {
    if (end != start) {
      const std::array<size_t, 2> run = {start, end - start};
      hash.Update(base::as_byte_span(run));
      hash.Update(bytes.subspan(start, end - start));
    }
  };
  for (size_t pos = stride; pos + kChunk <= bytes.size(); pos += kChunk) {
    if (bytes.subspan(pos, kChunk) == bytes.subspan(pos - stride, kChunk)) {
      append(pos);
      start = pos + kChunk;
    }
  }
  append(bytes.size());
}

// Sample across rows and columns, including images whose dimensions are
// multiples of the sample count. Only a full digest can authorize reuse.
uint64_t SamplePlane(base::span<const uint8_t> bytes) {
  uint64_t sample = 0;
  uint32_t phase = 0;
  for (int i = 0; i < 128; ++i) {
    sample = sample * 131 + bytes[(uint64_t{phase} * bytes.size()) >> 32];
    phase += 0x9e3779b9u;
  }
  return sample;
}

using BlockHistory = ImageBuffers::BlockHistory;

struct PixelBlock : EncodedBlock, BlockHistory::Strip {};

// Workers read only the previous capture. The writer records completed
// blocks in order and replaces the list once all readers have stopped.
// This never skips loading, layout, painting or reading the new pixels.
class BlockRecorder {
 public:
  explicit BlockRecorder(BlockHistory* previous = nullptr) : previous_(previous) {}

  bool Match(PixelBlock& block, const SkPixmap& pixels) const {
    if (!previous_ || pixels.rowBytes() != pixels.info().minRowBytes()) {
      return false;
    }
    const auto bytes = UNSAFE_BUFFERS(
        base::span(static_cast<const uint8_t*>(pixels.addr()),
                   pixels.computeByteSize()));
    block.sample = SamplePlane(bytes);
    const auto& strips = previous_->strips;
    const auto it = std::ranges::lower_bound(
        strips, block.top, {}, &BlockHistory::Strip::top);
    if (it == strips.end() || it->top != block.top || it->rows != block.rows ||
        it->sample != block.sample) {
      return false;
    }
    crypto::hash::Hasher hash(crypto::hash::kSha256);
    HashPlane(hash, bytes, pixels.rowBytes());
    hash.Finish(block.pixels.emplace());
    if (!it->compressed || it->pixels != block.pixels) {
      return false;
    }
    block.compressed = it->compressed;
    block.adler = it->adler;
    return true;
  }

  void Record(PixelBlock& block, base::span<const uint8_t> data) {
    if (!previous_ || next_.size() >= 64 || data.size() > remaining_) {
      return;
    }
    remaining_ -= data.size();
    if (block.pixels && !block.compressed) {
      block.compressed = base::MakeRefCounted<base::RefCountedBytes>(data);
    }
    next_.push_back(static_cast<const BlockHistory::Strip&>(block));
  }

  void Commit() {
    if (previous_) {
      previous_->strips = std::move(next_);
    }
  }

 private:
  const raw_ptr<BlockHistory> previous_;
  std::vector<BlockHistory::Strip> next_;
  size_t remaining_ = 512u << 10;
};


// Takes the image's rows from the top down as they become final.
class RowEncoder {
 public:
  virtual ~RowEncoder() = default;
  // The next `rows` rows of the pixmap are final.
  virtual base::expected<void, std::string> Append(const SkPixmap& whole,
                                                   int rows) {
    return base::unexpected("this encoder requires explicit pixel blocks");
  }
  // Every row has been appended; produce the file -- or, when the encoder
  // was given an open file, write the rest of it there and return nothing.
  virtual base::expected<Bytes, std::string> Finish() = 0;
  // How many rows, from the top, the encoder is finished with: rows below
  // this may be released. PNG and JPEG consume each completed block.
  // Lossy WebP may hold one row back, and lossless WebP reads the
  // whole picture at once and consumes nothing until Finish().
  virtual int consumed_rows() const = 0;
  // The encoded image's size once Finish() has run, held or written.
  size_t written() const { return written_; }

  // Zero means sequential input. Otherwise independent blocks start on a
  // multiple of this many rows. Each worker may release its pixels as soon
  // as EncodeBlock returns. Only the owning thread calls AppendBlock.
  virtual int BlockAlignment(bool whole_image, int strip_rows) const {
    return 0;
  }
  virtual base::expected<std::unique_ptr<EncodedBlock>, std::string>
  EncodeBlock(int first_row, const SkPixmap& pixels) {
    return base::unexpected("this encoder does not encode blocks");
  }
  virtual base::expected<void, std::string> AppendBlock(
      std::unique_ptr<EncodedBlock> block) {
    return base::unexpected("this encoder does not encode blocks");
  }

 protected:
  size_t written_ = 0;
};

// PNG, written here: the container is four chunk types and the payload is
// one zlib stream, and writing both is what lets the stream be produced by
// several threads at once.
//
// It used to go through skia's Rust encoder, which took rows incrementally
// and compressed them on the calling thread with miniz at level 1 -- and on
// most pages that was the single largest cost of a capture: 3.5 ms of the 6
// a simple 1280x720 page took, 8 of 13 on a page of gradients, with every
// raster thread idle for the duration. A deflate stream does not have to be
// produced by one thread. Each strip is compressed on the thread that
// rastered it, as its own run of deflate blocks ending on a byte boundary
// (a sync flush), and the runs are concatenated in row order: that is one
// valid stream, the way pigz builds one, with the final empty block and the
// Adler-32 -- combined from the runs' own -- appended at the end. Each run
// starts with an empty window rather than the previous run's tail, which
// costs a fraction of a percent on a 128-row strip and is what makes the
// runs independent. The filter is Up, except on a run's first row, which
// uses Sub so that a run reads only its own rows.
//
// Level 1 through //third_party/zlib, whose deflate_fast is the same
// algorithm miniz's level 1 is, so the files are about the size they were;
// chromium's zlib hashes and checksums with SIMD, which is most of why one
// thread is already faster than before.
class PngBlockEncoder final : public RowEncoder {
  using History = ImageBuffers::BlockHistory;

 public:
  static base::expected<std::unique_ptr<RowEncoder>, std::string> Make(
      const SkPixmap& whole,
      bool opaque,
      base::File output,
      History* history) {
    if (whole.colorType() != kBGRA_8888_SkColorType &&
        whole.colorType() != kRGBA_8888_SkColorType) {
      return base::unexpected("the png encoder needs 32-bit pixels");
    }
    auto encoder = base::WrapUnique(
        new PngBlockEncoder(whole, opaque, std::move(output), history));
    if (auto started = encoder->WriteHeader(); !started.has_value()) {
      return base::unexpected(started.error());
    }
    return std::unique_ptr<RowEncoder>(std::move(encoder));
  }

  int BlockAlignment(bool, int) const override { return 1; }

  // Any thread. The supplied pixels can belong to a worker's strip surface;
  // first_row is their destination in the output, not their address here.
  base::expected<std::unique_ptr<EncodedBlock>, std::string> EncodeBlock(
      int first_row,
      const SkPixmap& pixels) override {
    const int rows = pixels.height();
    if (rows <= 0 || first_row < 0 || first_row + rows > whole_.height() ||
        pixels.width() != whole_.width() ||
        pixels.colorType() != whole_.colorType() || !pixels.addr()) {
      return base::unexpected("png block rows are out of range");
    }
    auto block = std::make_unique<Block>();
    block->top = first_row;
    block->rows = rows;
    const size_t pixel_bytes = static_cast<size_t>(whole_.width()) * bpp_;
    const size_t row_bytes = 1 + pixel_bytes;
    block->raw_bytes = row_bytes * static_cast<size_t>(rows);
    if (history_.Match(*block, pixels)) {
      return std::unique_ptr<EncodedBlock>(std::move(block));
    }

    if (adaptive_) {
      if (auto encoded = png::TryCompress(pixels, opaque_)) {
        block->chunk = std::move(encoded->chunk);
        block->adler = encoded->adler;
        FrameChunk("IDAT", block->chunk);
        return std::unique_ptr<EncodedBlock>(std::move(block));
      }
    }

    z_stream stream = {};
    if (deflateInit2(&stream, kLevel, Z_DEFLATED, /*windowBits=*/-15,
                     /*memLevel=*/8, Z_DEFAULT_STRATEGY) != Z_OK) {
      return base::unexpected("could not start the png deflate stream");
    }
    std::vector<uint8_t> scanline(row_bytes);
    const size_t stride = static_cast<size_t>(whole_.width()) * 4;
    const SkImageInfo rgba = SkImageInfo::Make(
        whole_.width(), 1, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
    // Only alpha needs two unpremultiplied rows. Let Skia write directly
    // into the next one, keeping the other for the Up predictor.
    std::vector<uint8_t> current(opaque_ ? 0 : stride);
    std::vector<uint8_t> previous(opaque_ ? 0 : stride);
    base::span<const uint8_t> above;
    bool repeated = false;
    // Most strips only need a few KB. Let deflate touch the destination
    // once and expose only the prefix it actually wrote.
    const size_t pixel_capacity =
        row_bytes * static_cast<size_t>(rows) / 2 + 1024;
    size_t capacity = std::min(size_t{64} << 10, pixel_capacity);
    block->chunk = base::HeapArray<uint8_t>::Uninit(capacity + kFramingBytes);
    stream.next_out = block->chunk.subspan(8u).data();
    stream.avail_out = static_cast<uInt>(capacity);
    uLong adler = adler32(0L, Z_NULL, 0);
    // Give zlib two dictionary windows (plus lookahead) to discover real
    // matches. A repeated texture can have perfectly uniform residuals.
    const int probe_row = static_cast<int>(((64u << 10) + 512) / row_bytes);

    for (int row = 0; row < rows; ++row) {
      // SAFETY: EncodeBlock checked that this is a 32-bit pixmap and the
      // row lies inside the supplied block. Ignore any padding at the end.
      const auto raw = UNSAFE_BUFFERS(
          base::span(static_cast<const uint8_t*>(pixels.addr(0, row)), stride));
      scanline[0] = row == 0 ? 1 : 2;
      auto out = base::span(scanline).subspan(1u);
      if (!above.empty() && raw == above) {
        if (!repeated) {
          std::ranges::fill(out, 0);
        }
        repeated = true;
      } else {
        repeated = false;
        if (opaque_) {
          png::FilterRgb(raw, above, out, bgra_);
        } else {
          if (!pixels.readPixels(rgba, current.data(), stride, 0, row)) {
            deflateEnd(&stream);
            return base::unexpected("could not unpremultiply the PNG row");
          }
          png::FilterRgba(current, base::span(previous).first(row ? stride : 0),
                          out);
          current.swap(previous);
        }
      }
      above = raw;
      adler = adler32(adler, scanline.data(), static_cast<uInt>(row_bytes));
      stream.next_in = scanline.data();
      stream.avail_in = static_cast<uInt>(row_bytes);
      // Sync-flush after the last row so that the run ends on a byte
      // boundary, which is what lets the next run follow it.
      const int flush = row + 1 == rows ? Z_SYNC_FLUSH : Z_NO_FLUSH;
      for (;;) {
        const int result = deflate(&stream, flush);
        if (result != Z_OK && result != Z_BUF_ERROR) {
          deflateEnd(&stream);
          return base::unexpected("png deflate failed");
        }
        if (stream.avail_out != 0 && stream.avail_in == 0) {
          break;
        }
        // Once the small buffer fills, jump to the pixel-based estimate.
        // Noise must not pay for doubling through every intermediate size.
        const size_t used = capacity - stream.avail_out;
        capacity = std::max(capacity * 2, pixel_capacity);
        auto larger =
            base::HeapArray<uint8_t>::Uninit(capacity + kFramingBytes);
        larger.subspan(8u, used).copy_from(block->chunk.subspan(8u, used));
        block->chunk = std::move(larger);
        stream.next_out = block->chunk.subspan(8u + used).data();
        stream.avail_out = static_cast<uInt>(capacity - used);
      }
      if (row == probe_row && adaptive_ && opaque_ && row + 1 < rows &&
          block->raw_bytes >= (256u << 10) && stream.avail_out > (32u << 10) &&
          stream.total_out * 10 >= stream.total_in * 9 &&
          NoisyTail(pixels, row + 1)) {
        // The input is consumed and there is room to flush the current
        // block. Z_BUF_ERROR simply leaves the old parameters in place.
        const int changed =
            deflateParams(&stream, Z_NO_COMPRESSION, Z_DEFAULT_STRATEGY);
        if (changed != Z_OK && changed != Z_BUF_ERROR) {
          deflateEnd(&stream);
          return base::unexpected("could not change the png deflate level");
        }
      }
    }
    const size_t size = block->chunk.size() - stream.avail_out;
    block->chunk = std::move(block->chunk).take_first(size);
    deflateEnd(&stream);
    // Finish the CRC here while the data is hot. The writer only appends
    // complete chunks in order, including on a hit from the previous image.
    FrameChunk("IDAT", block->chunk);
    block->adler = static_cast<uint32_t>(adler);
    return std::unique_ptr<EncodedBlock>(std::move(block));
  }

  // The owning thread, in row order.
  base::expected<void, std::string> AppendBlock(
      std::unique_ptr<EncodedBlock> encoded) override {
    auto* block = static_cast<Block*>(encoded.get());
    if (block->top != consumed_) {
      return base::unexpected("png blocks were appended out of order");
    }
    const base::span<const uint8_t> data =
        block->compressed ? base::span(block->compressed->as_vector())
                      : base::span<const uint8_t>(block->chunk);
    if (!writer_.Append(data)) {
      return base::unexpected("could not write the png data");
    }
    history_.Record(*block, data);
    adler_ = adler32_combine(adler_, block->adler,
                             static_cast<z_off_t>(block->raw_bytes));
    consumed_ += block->rows;
    return base::ok();
  }

  int consumed_rows() const override { return consumed_; }

  base::expected<Bytes, std::string> Finish() override {
    if (consumed_ != whole_.height()) {
      return base::unexpected("the png encoder did not receive every row");
    }
    // The stream's end: one final, empty, stored block (BFINAL set, LEN 0)
    // and the checksum of everything the blocks compressed.
    uint8_t tail[9] = {0x01, 0x00, 0x00, 0xFF, 0xFF};
    WriteBigEndian(base::span(tail).subspan(5u, 4u),
                   static_cast<uint32_t>(adler_));
    if (!WriteChunk("IDAT", tail) || !WriteChunk("IEND", {})) {
      return base::unexpected("could not finish the png");
    }
    history_.Commit();
    written_ = writer_.size();
    return writer_.Finish();
  }

 private:
  struct Block final : PixelBlock {
    base::HeapArray<uint8_t> chunk;
    size_t raw_bytes = 0;
  };

  // gfx::PNGCodec::FastEncodeBGRASkBitmap's level, and the Rust encoder's
  // "low": a screenshot is encoded once and read many times, but by a
  // pipeline that spends nothing on the file after this returns, and the
  // difference between levels 1 and 6 is a third of the size for three
  // times the work.
  static constexpr int kLevel = 1;

  // A noisy header may be followed by flat text. Sample the remaining
  // Up-filtered RGB deltas before switching to stored blocks. For N uniform
  // bytes the expected number of equal pairs is N*(N-1)/(2*256).
  static bool NoisyTail(const SkPixmap& pixels, int first) {
    constexpr int kRows = 16;
    constexpr int kColumns = 32;
    constexpr unsigned kSamples = kRows * kColumns * 3;
    std::array<unsigned, 256> counts{};
    unsigned pairs = 0;
    for (int j = 0; j < kRows; ++j) {
      const int y =
          first + (pixels.height() - first) * (2 * j + 1) / (2 * kRows);
      for (int i = 0; i < kColumns; ++i) {
        const int x = static_cast<int>(int64_t{pixels.width()} * (2 * i + 1) /
                                       (2 * kColumns));
        const uint32_t pixel = *pixels.addr32(x, y);
        const uint32_t above = *pixels.addr32(x, y - 1);
        for (int shift = 0; shift < 24; shift += 8) {
          const auto delta =
              static_cast<uint8_t>((pixel >> shift) - (above >> shift));
          pairs += counts[delta]++;
        }
      }
    }
    return pairs < kSamples * (kSamples + 128) / 512;
  }

  PngBlockEncoder(const SkPixmap& whole,
                  bool opaque,
                  base::File output,
                  History* history)
      : whole_(whole),
        opaque_(opaque),
        bpp_(opaque ? 3 : 4),
        bgra_(whole.colorType() == kBGRA_8888_SkColorType),
        writer_(EncodedCapacity(whole), std::move(output)),
        history_(history) {}

  base::expected<void, std::string> WriteHeader() {
    static constexpr uint8_t kSignature[8] = {0x89, 'P',  'N',  'G',
                                              '\r', '\n', 0x1A, '\n'};
    uint8_t ihdr[13] = {};
    WriteBigEndian(base::span(ihdr).first(4u),
                   static_cast<uint32_t>(whole_.width()));
    WriteBigEndian(base::span(ihdr).subspan(4u, 4u),
                   static_cast<uint32_t>(whole_.height()));
    ihdr[8] = 8;                // bit depth
    ihdr[9] = opaque_ ? 2 : 6;  // colour type: RGB, or RGBA
    ihdr[10] = 0;               // deflate
    ihdr[11] = 0;               // filter method 0
    ihdr[12] = 0;               // no interlace
    // The zlib header opens the first IDAT: CM 8, CINFO 7, FLEVEL "fastest",
    // check bits so that the pair is a multiple of 31.
    static constexpr uint8_t kZlibHeader[2] = {0x78, 0x01};
    if (!writer_.Append(kSignature) || !WriteChunk("IHDR", ihdr) ||
        !WriteChunk("IDAT", kZlibHeader)) {
      return base::unexpected("could not write the png header");
    }
    return base::ok();
  }

  // Length and type precede the payload. Its CRC includes the type.
  static constexpr size_t kFramingBytes = png::kFramingBytes;
  static void FrameChunk(const char (&type)[5], base::span<uint8_t> chunk) {
    const auto length = static_cast<uint32_t>(chunk.size() - kFramingBytes);
    WriteBigEndian(chunk.first(4u), length);
    chunk.subspan(4u, 4u).copy_from(base::as_byte_span(type).first(4u));
    const auto crc = crc32(0, chunk.subspan(4u).data(), length + 4);
    WriteBigEndian(chunk.last(4u), static_cast<uint32_t>(crc));
  }

  bool WriteChunk(const char (&type)[5], base::span<const uint8_t> data) {
    // Only the fixed framing chunks come through here. IHDR is the largest.
    std::array<uint8_t, kFramingBytes + 13> storage;
    auto chunk = base::span(storage).first(data.size() + kFramingBytes);
    chunk.subspan(8u, data.size()).copy_from(data);
    FrameChunk(type, chunk);
    return writer_.Append(chunk);
  }

  static void WriteBigEndian(base::span<uint8_t> out, uint32_t value) {
    out[0] = static_cast<uint8_t>(value >> 24);
    out[1] = static_cast<uint8_t>(value >> 16);
    out[2] = static_cast<uint8_t>(value >> 8);
    out[3] = static_cast<uint8_t>(value);
  }

  const SkPixmap whole_;
  const bool opaque_;
  const size_t bpp_;
  const bool bgra_;
  Bytes::Writer writer_;
  const bool adaptive_ = EnvInt("SHOT_PNG_ADAPTIVE", 1) != 0;
  BlockRecorder history_;
  int consumed_ = 0;
  uLong adler_ = 1;
};

// Encode independent JPEG restart intervals when the strips line up with
// MCU rows. Otherwise feed one scan in order. Both paths use libjpeg-turbo
// with the standard Huffman tables. Optimising the tables would buffer every
// coefficient until the last row (177 MB for a 1440 x 40944 page).
class JpegRowEncoder final : public RowEncoder {
 public:
  static base::expected<std::unique_ptr<RowEncoder>, std::string> Make(
      const SkPixmap& whole,
      int quality,
      base::File output,
      BlockHistory* history) {
    if (whole.colorType() != kBGRA_8888_SkColorType &&
        whole.colorType() != kRGBA_8888_SkColorType) {
      return base::unexpected("the jpeg encoder needs 32-bit pixels");
    }
    auto encoder =
        base::WrapUnique(new JpegRowEncoder(whole, quality, std::move(output), history));
    return std::unique_ptr<RowEncoder>(std::move(encoder));
  }

  ~JpegRowEncoder() override {
    if (started_) {
      jpeg_destroy_compress(&info_);
    }
  }

  // libjpeg's default 4:2:0 interleaved scans have one 16x16 MCU per
  // chroma block. At a restart all DC predictors reset and the previous
  // bitstream is byte-aligned. This is also how each new encoder starts.
  int BlockAlignment(bool whole_image, int strip_rows) const override {
    const int rows = std::min(strip_rows, whole_.height());
    const int mcus = ((whole_.width() + 15) / 16) * ((rows + 15) / 16);
    if (!whole_image || mcus > 65535 ||
        (rows != whole_.height() && rows % 16 != 0) ||
        static_cast<int64_t>(whole_.width()) * whole_.height() < 64 * 1024 ||
        whole_.height() < 96 || EnvInt("SHOT_JPEG_BLOCKS", 1) == 0) {
      return 0;
    }
    return 16;
  }

  base::expected<std::unique_ptr<EncodedBlock>, std::string> EncodeBlock(
      int first_row,
      const SkPixmap& pixels) override {
    auto block = std::make_unique<Block>();
    block->top = first_row;
    block->rows = pixels.height();
    if (history_.Match(*block, pixels)) {
      return std::unique_ptr<EncodedBlock>(std::move(block));
    }
    JpegRowEncoder part(pixels, quality_, base::File(), nullptr);
    if (!part.Start(0) || !part.WriteHeaders(/*keep=*/false)) {
      return base::unexpected("could not start the jpeg scan");
    }
    auto result = part.Append(pixels, pixels.height());
    if (!result.has_value()) {
      return base::unexpected(result.error());
    }
    auto data = part.Finish();
    if (!data.has_value()) {
      return base::unexpected(data.error());
    }
    block->scan = std::move(*data);
    return std::unique_ptr<EncodedBlock>(std::move(block));
  }

  base::expected<void, std::string> AppendBlock(
      std::unique_ptr<EncodedBlock> encoded) override {
    auto* block = static_cast<Block*>(encoded.get());
    const base::span<const uint8_t> data = block->compressed ? base::span(block->compressed->as_vector()) : block->scan.span();
    const bool last = consumed_ + block->rows == whole_.height();
    if (block->top != consumed_ || block->rows <= 0 ||
        consumed_ + block->rows > whole_.height() ||
        (!last && block->rows % 16 != 0) || data.size() < 2 ||
        data[data.size() - 2] != 0xff || data.back() != JPEG_EOI) {
      return base::unexpected("invalid jpeg interval");
    }
    if (consumed_ == 0) {
      interval_rows_ = block->rows;
      if (!Start(last ? 0 : interval_rows_ / 16) ||
          !WriteHeaders(/*keep=*/true)) {
        return base::unexpected("could not write the jpeg header");
      }
    } else {
      if (block->rows > interval_rows_ ||
          (!last && block->rows != interval_rows_)) {
        return base::unexpected("unequal jpeg intervals");
      }
      const uint8_t restart[] = {
          0xff, static_cast<uint8_t>(JPEG_RST0 + (restart_++ & 7))};
      if (!writer_.Append(restart)) {
        return base::unexpected("could not write a jpeg restart");
      }
    }
    // Each worker finished its scan, including pad bits and an EOI.
    // Only the last EOI belongs in the concatenated image.
    if (!writer_.Append(last ? data : data.first(data.size() - 2))) {
      return base::unexpected("could not write the jpeg scan");
    }
    history_.Record(*block, data);
    consumed_ += block->rows;
    return base::ok();
  }

  base::expected<void, std::string> Append(const SkPixmap& whole,
                                           int rows) override {
    if (!started_ && !Start(0)) {
      return base::unexpected("could not start the jpeg encoder");
    }
    if (setjmp(error_.jump)) {
      return base::unexpected("the jpeg encoder failed on the image's rows");
    }
    for (int r = 0; r < rows; ++r) {
      // libjpeg reads the row and does not write it, but its API predates
      // const.
      JSAMPROW row = static_cast<JSAMPROW>(
          const_cast<void*>(whole.addr(0, consumed_ + r)));
      if (jpeg_write_scanlines(&info_, &row, 1) != 1) {
        return base::unexpected("the jpeg encoder rejected a row");
      }
    }
    consumed_ += rows;
    return base::ok();
  }

  int consumed_rows() const override { return consumed_; }

  base::expected<Bytes, std::string> Finish() override {
    if (!started_ || consumed_ != whole_.height()) {
      return base::unexpected("the jpeg encoder did not receive every row");
    }
    if (!interval_rows_) {
      if (setjmp(error_.jump)) {
        return base::unexpected("the jpeg encoder failed to finish");
      }
      jpeg_finish_compress(&info_);
    }
    history_.Commit();
    written_ = writer_.size();
    return writer_.Finish();
  }

 private:
  struct Block final : PixelBlock {
    Bytes scan;
  };
  struct ErrorManager {
    jpeg_error_mgr pub;
    jmp_buf jump;
  };
  struct Destination {
    jpeg_destination_mgr pub;
    JpegRowEncoder* self;
  };
  static constexpr size_t kChunk = 64 << 10;

  JpegRowEncoder(const SkPixmap& whole, int quality, base::File output, BlockHistory* history)
      : whole_(whole),
        quality_(quality),
        writer_(EncodedCapacity(whole), std::move(output)),
        history_(history) {}

  static void OnError(j_common_ptr info) {
    longjmp(reinterpret_cast<ErrorManager*>(info->err)->jump, 1);
  }
  static void OnMessage(j_common_ptr) {}
  static void InitDestination(j_compress_ptr info) {
    auto* self = reinterpret_cast<Destination*>(info->dest)->self;
    self->destination_.pub.next_output_byte = self->chunk_.data();
    self->destination_.pub.free_in_buffer = kChunk;
  }
  static boolean EmptyOutputBuffer(j_compress_ptr info) {
    // libjpeg's contract: the whole buffer is full, regardless of
    // free_in_buffer.
    auto* self = reinterpret_cast<Destination*>(info->dest)->self;
    if (!self->writer_.Append(self->chunk_.as_span())) {
      OnError(reinterpret_cast<j_common_ptr>(info));
    }
    InitDestination(info);
    return TRUE;
  }
  static void TermDestination(j_compress_ptr info) {
    auto* self = reinterpret_cast<Destination*>(info->dest)->self;
    const size_t used = kChunk - self->destination_.pub.free_in_buffer;
    if (!self->writer_.Append(self->chunk_.first(used))) {
      OnError(reinterpret_cast<j_common_ptr>(info));
    }
  }

  // The first scanline call emits the frame and scan headers before reading
  // any input (jcapistd.c). Keep the full image header on the consumer, and
  // rewind each worker's private buffer to discard its local header. No
  // parsing or patching the compressed bytes, and no dummy pixels.
  bool WriteHeaders(bool keep) {
    if (setjmp(error_.jump)) {
      return false;
    }
    const size_t before = destination_.pub.free_in_buffer;
    jpeg_write_scanlines(&info_, nullptr, 0);
    if (destination_.pub.free_in_buffer >= before || writer_.size() != 0) {
      return false;
    }
    if (keep) {
      TermDestination(&info_);
    } else {
      InitDestination(&info_);
    }
    return true;
  }

  bool Start(int restart_rows) {
    chunk_ = base::HeapArray<uint8_t>::Uninit(kChunk);
    info_.err = jpeg_std_error(&error_.pub);
    error_.pub.error_exit = &OnError;
    error_.pub.output_message = &OnMessage;
    if (setjmp(error_.jump)) {
      return false;
    }
    jpeg_create_compress(&info_);
    started_ = true;
    destination_.pub.init_destination = &InitDestination;
    destination_.pub.empty_output_buffer = &EmptyOutputBuffer;
    destination_.pub.term_destination = &TermDestination;
    destination_.self = this;
    info_.dest = &destination_.pub;
    info_.image_width = static_cast<JDIMENSION>(whole_.width());
    info_.image_height = static_cast<JDIMENSION>(whole_.height());
    info_.input_components = 4;
    info_.in_color_space = whole_.colorType() == kBGRA_8888_SkColorType
                               ? JCS_EXT_BGRA
                               : JCS_EXT_RGBA;
    jpeg_set_defaults(&info_);
    jpeg_set_quality(&info_, quality_, TRUE);
    info_.restart_in_rows = restart_rows;
    // The defaults leave chroma at 4:2:0, which is what skia's encoder and
    // every browser screenshot use, and the standard Huffman tables. Optimised
    // tables are a second pass over every coefficient, buffered whole --
    // three bytes a pixel, 177 MB for a 1440 x 40944 page -- and on the
    // images that could afford the buffer they were measured at 35-38% of the
    // encode for 5-10% smaller files: 0.9 -> 0.55 ms on an 800 x 450 card,
    // 2.3 -> 1.5 ms on a 1280 x 720 page of photographs, the decoded pixels
    // the same either way. The time is what a screenshot pays for on every
    // capture; the bytes it pays for once.
    info_.optimize_coding = FALSE;
    jpeg_start_compress(&info_, TRUE);
    return true;
  }

  const SkPixmap whole_;
  const int quality_;
  int interval_rows_ = 0;
  int restart_ = 0;
  Bytes::Writer writer_;
  BlockRecorder history_;
  base::HeapArray<uint8_t> chunk_;
  ErrorManager error_ = {};
  Destination destination_ = {};
  jpeg_compress_struct info_ = {};
  bool started_ = false;
  int consumed_ = 0;
};

using WebpHistory = ImageBuffers::WebpHistory;

// Both encoders have finished conversion before this point. Check each
// actual input plane, including odd chroma edges and any alpha channel.
// Never include row padding or assume that two planes are adjacent.
std::optional<WebpHistory::Digest> WebpFingerprint(
    WebpHistory& history,
    const WebPPicture& p,
    int quality) {
  const size_t rows = static_cast<size_t>(p.height);
  auto plane = [](const uint8_t* ptr, int stride, size_t height) {
    // SAFETY: the encoder owns a full picture with this many rows and
    // the caller checks each plane's compact row stride below.
    return UNSAFE_BUFFERS(
        base::span(ptr, static_cast<size_t>(stride) * height));
  };
  std::array<base::span<const uint8_t>, 4> planes{};
  if (p.use_argb) {
    if (p.argb_stride != p.width) {
      return std::nullopt;
    }
    planes[0] = plane(reinterpret_cast<const uint8_t*>(p.argb),
                      p.argb_stride * 4, rows);
  } else {
    if (p.y_stride != p.width || p.uv_stride != (p.width + 1) / 2 ||
        (p.a && p.a_stride != p.width)) {
      return std::nullopt;
    }
    planes[0] = plane(p.y, p.y_stride, rows);
    planes[1] = plane(p.u, p.uv_stride, (rows + 1) / 2);
    planes[2] = plane(p.v, p.uv_stride, (rows + 1) / 2);
    if (p.a) {
      planes[3] = plane(p.a, p.a_stride, rows);
    }
  }

  // A sample is only a quick reason to decline hashing. Never use it
  // to accept a match.
  WebpHistory::Sample sample{p.width, p.height, quality, p.a != nullptr,
                             SamplePlane(planes[0])};
  if (history.sample != sample) {
    history.sample = sample;
    return std::nullopt;
  }
  crypto::hash::Hasher hash(crypto::hash::kSha256);
  for (size_t i = 0; i < planes.size(); ++i) {
    if (!planes[i].empty()) {
      const size_t height = i == 1 || i == 2 ? (rows + 1) / 2 : rows;
      HashPlane(hash, planes[i], planes[i].size() / height);
    }
  }
  WebpHistory::Digest digest;
  hash.Finish(digest);
  return digest;
}

struct WebpDestination {
  Bytes::Writer& writer;
  raw_ptr<WebpHistory> recording;

  static int Write(const uint8_t* data, size_t size, const WebPPicture* picture) {
    auto* out = static_cast<WebpDestination*>(picture->custom_ptr);
    // SAFETY: libwebp hands us size bytes at data.
    const auto bytes = UNSAFE_BUFFERS(base::span(data, size));
    if (!out->writer.Append(bytes)) {
      return 0;
    }
    if (out->recording) {
      auto& saved = out->recording->encoded;
      constexpr size_t kLimit = 256u << 10;
      if (size <= kLimit - saved.size()) {
        if (saved.size() + size > saved.capacity()) {
          saved.reserve(std::min(kLimit, std::max(saved.capacity() * 2,
                                                 saved.size() + size)));
        }
        saved.insert(saved.end(), bytes.begin(), bytes.end());
      } else {
        *out->recording = {};
        out->recording = nullptr;
      }
    }
    return 1;
  }
};

base::expected<Bytes, std::string> EncodeWebp(
    WebPPicture& picture, const WebPConfig& config, Bytes::Writer& writer,
    WebpHistory* history, size_t& written) {
  const auto digest = history ? WebpFingerprint(
      *history, picture, static_cast<int>(config.quality)) : std::nullopt;
  if (history) {
    if (digest && history->digest == digest) {
      if (!writer.Append(history->encoded)) {
        return base::unexpected("could not write the WebP image");
      }
      written = writer.size();
      return writer.Finish();
    }
    history->digest.reset();
    history->encoded.clear();
  }

  WebpDestination out{writer, digest ? history : nullptr};
  picture.writer = &WebpDestination::Write;
  picture.custom_ptr = &out;
  if (!(config.lossless ? WebPEncodeLosslessInPlace(&config, &picture)
                        : WebPEncode(&config, &picture))) {
    return base::unexpected("could not encode the image as WebP");
  }
  written = writer.size();
  auto bytes = writer.Finish();
  if (history && written > (256u << 10)) {
    // Avoid hashing or recording another oversized output on the next call.
    *history = {};
  } else if (bytes.has_value() && out.recording) {
    history->digest = digest;
  }
  return bytes;
}

// Lossy WebP. libwebp encodes from planar YUV, so each band of rows is
// converted as it arrives and only the YUV -- 1.5 bytes a pixel -- accumulates
// until the end. A band starts on an even row, which makes its 2x2 chroma
// blocks the blocks a whole-picture conversion would have formed.
class WebpLossyRowEncoder final : public RowEncoder {
 public:
  static base::expected<std::unique_ptr<RowEncoder>, std::string>
  Make(const SkPixmap& whole, bool opaque, int quality, base::File output,
       WebpHistory* history) {
    auto encoder = base::WrapUnique(
        new WebpLossyRowEncoder(whole, opaque, quality, std::move(output), history));
    if (!WebPPictureInit(&encoder->picture_)) {
      return base::unexpected("libwebp is not the version this was built for");
    }
    encoder->picture_.width = whole.width();
    encoder->picture_.height = whole.height();
    encoder->picture_.use_argb = 0;
    encoder->picture_.colorspace = opaque ? WEBP_YUV420 : WEBP_YUV420A;
    if (!WebPPictureAlloc(&encoder->picture_)) {
      return base::unexpected("could not allocate the WebP picture");
    }
    return std::unique_ptr<RowEncoder>(std::move(encoder));
  }

  ~WebpLossyRowEncoder() override { WebPPictureFree(&picture_); }

  // Two rows share one chroma row. All strips start on an even row when
  // the image is a single slice. Across slice boundaries we may need to
  // retain the last row until the following slice arrives.
  int BlockAlignment(bool whole_image, int) const override {
    return whole_image ? 2 : 0;
  }

  base::expected<std::unique_ptr<EncodedBlock>, std::string> EncodeBlock(
      int first_row,
      const SkPixmap& pixels) override {
    if (!Convert(first_row, pixels)) {
      return base::unexpected("could not convert the image's rows for WebP");
    }
    return std::unique_ptr<EncodedBlock>(
        std::make_unique<Band>(first_row, pixels.height()));
  }

  base::expected<void, std::string> AppendBlock(
      std::unique_ptr<EncodedBlock> block) override {
    const auto& band = static_cast<const Band&>(*block);
    if (band.top != converted_) {
      return base::unexpected("WebP bands were appended out of order");
    }
    converted_ += band.rows;
    return base::ok();
  }

  base::expected<void, std::string> Append(const SkPixmap& whole,
                                           int rows) override {
    row_ += rows;
    const int end = row_ == picture_.height ? row_ : row_ & ~1;
    if (end > converted_) {
      SkPixmap band;
      const auto bounds = SkIRect::MakeLTRB(0, converted_, picture_.width, end);
      if (!whole.extractSubset(&band, bounds) || !Convert(converted_, band)) {
        return base::unexpected("could not convert the image's rows for WebP");
      }
      converted_ = end;
    }
    return base::ok();
  }

  int consumed_rows() const override { return converted_; }

  base::expected<Bytes, std::string> Finish() override {
    if (converted_ != picture_.height) {
      return base::unexpected("the WebP encoder did not receive every row");
    }
    WebPConfig config;
    if (!WebPConfigPreset(&config, WEBP_PRESET_DEFAULT,
                          static_cast<float>(quality_))) {
      return base::unexpected("could not configure the WebP encoder");
    }
    // Lossy, with libwebp's own second thread, which skia leaves off: the
    // encoder's analysis and its filtering then overlap, for the same bytes
    // out.
    //
    // Method 2 rather than skia's 3. From 3 up libwebp chooses each
    // macroblock's mode by rate-distortion search, and that search was the
    // whole encode: an 800 x 450 card took 16-18 ms to encode at 3 and 6.5-8
    // at 2, a 1280 x 720 page of photographs 21 ms less, for files 3-4%
    // larger at the same PSNR (47.7 -> 47.4 dB on the card, 37.53 -> 37.49
    // on the photographs) -- the two decode to within a third of a level of
    // each other on average. Methods 1 and 0 save little more time and cost
    // 12-16% of the bytes; 4 costs what 3 does.
    config.lossless = 0;
    config.method = 2;
    config.thread_level = 1;
    Bytes::Writer writer(capacity_, std::move(output_));
    return EncodeWebp(picture_, config, writer, history_, written_);
  }

 private:
  WebpLossyRowEncoder(const SkPixmap& whole,
                      bool opaque,
                      int quality,
                      base::File output,
                      WebpHistory* history)
      : capacity_(EncodedCapacity(whole)),
        opaque_(opaque),
        quality_(quality),
        output_(std::move(output)),
        history_(history) {}

  struct Band final : public EncodedBlock {
    Band(int start, int height) : top(start), rows(height) {}
    const int top;
    const int rows;
  };

  // Each worker writes only its own Y, U, V and optional alpha rows.
  // No temporary YUV picture and no second copy into the final planes.
  bool Convert(int top, const SkPixmap& pixels) {
    if (pixels.width() != picture_.width || !pixels.addr()) {
      return false;
    }
    if (opaque_) {
      return WebPPictureImport32Rows(
          &picture_, top, pixels.height(),
          static_cast<const uint8_t*>(pixels.addr()),
          static_cast<int>(pixels.rowBytes()),
          pixels.colorType() == kBGRA_8888_SkColorType);
    }

    // Skia's unpremultiplication is part of the output contract. Bound
    // the temporary RGBA to a few chroma rows even for very tall strips.
    constexpr int kBatch = 16;
    const int stride = picture_.width * 4;
    auto rgba = base::HeapArray<uint8_t>::Uninit(
        static_cast<size_t>(stride) * std::min(kBatch, pixels.height()));
    for (int y = 0; y < pixels.height(); y += kBatch) {
      const int rows = std::min(kBatch, pixels.height() - y);
      const SkImageInfo info = SkImageInfo::Make(
          picture_.width, rows, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
      if (!pixels.readPixels(info, rgba.data(), stride, 0, y) ||
          !WebPPictureImport32Rows(&picture_, top + y, rows, rgba.data(),
                                   stride, /*bgra=*/false)) {
        return false;
      }
    }
    return true;
  }

  const size_t capacity_;
  const bool opaque_;
  const int quality_;
  base::File output_;
  const raw_ptr<WebpHistory> history_;
  WebPPicture picture_ = {};
  int row_ = 0;
  int converted_ = 0;
};

// Lossless WebP needs the whole picture. Once all strips have joined, the
// encoder has exclusive access and can transform the raster in place.
class WebpLosslessRowEncoder final : public RowEncoder {
 public:
  WebpLosslessRowEncoder(WindowedBitmap& bitmap,
                         const SkPixmap& whole,
                         bool opaque,
                         int quality,
                         base::File output,
                         WebpHistory* history)
      : bitmap_(&bitmap),
        whole_(whole),
        opaque_(opaque),
        quality_(quality),
        output_(std::move(output)),
        history_(history) {}

  int consumed_rows() const override { return 0; }

  base::expected<void, std::string> Append(const SkPixmap&, int rows) override {
    // libwebp reads 0xAARRGGBB words: BGRA bytes, unpremultiplied. The rows
    // are ours, so they are converted where they are, a row at a time.
    const SkImageInfo row_info = SkImageInfo::Make(
        whole_.width(), 1, kBGRA_8888_SkColorType,
        opaque_ ? kOpaque_SkAlphaType : kUnpremul_SkAlphaType);
    const bool in_place_ok =
        whole_.colorType() == kBGRA_8888_SkColorType &&
        (opaque_ || whole_.alphaType() != kPremul_SkAlphaType);
    if (!in_place_ok) {
      row_buffer_.resize(row_info.minRowBytes());
      for (int r = row_; r < row_ + rows; ++r) {
        SkPixmap src;
        if (!whole_.extractSubset(&src,
                                  SkIRect::MakeXYWH(0, r, whole_.width(), 1)) ||
            !src.readPixels(row_info, row_buffer_.data(),
                            row_info.minRowBytes())) {
          return base::unexpected(
              "could not convert the image's rows for WebP");
        }
        // SAFETY: `src` is one row of the bitmap, minRowBytes() wide.
        UNSAFE_BUFFERS(base::span(static_cast<uint8_t*>(src.writable_addr()),
                                  row_info.minRowBytes()))
            .copy_from(row_buffer_);
      }
    }
    row_ += rows;
    return base::ok();
  }

  base::expected<Bytes, std::string> Finish() override {
    if (row_ != whole_.height()) {
      return base::unexpected("the WebP encoder did not receive every row");
    }
    WebPConfig config;
    if (!WebPConfigPreset(&config, WEBP_PRESET_DEFAULT,
                          static_cast<float>(quality_))) {
      return base::unexpected("could not configure the WebP encoder");
    }
    // The settings skia's encoder picks for lossless, plus the second thread.
    config.lossless = 1;
    config.method = 0;
    config.thread_level = 1;
    WebPPicture picture;
    if (!WebPPictureInit(&picture)) {
      return base::unexpected("libwebp is not the version this was built for");
    }
    picture.width = whole_.width();
    picture.height = whole_.height();
    picture.use_argb = 1;
    picture.argb = static_cast<uint32_t*>(const_cast<void*>(whole_.addr()));
    picture.argb_stride = static_cast<int>(whole_.rowBytes() / 4);
    // The final entropy pass is the last reader of each literal row. Give
    // back complete input pages before committing more pages for the output.
    WebPConsumedRows consumed = {
        bitmap_.get(), [](void* context, int end) {
          static_cast<WindowedBitmap*>(context)->ReleaseRows(end);
        }};
    if (!bitmap_->retained()) {
      picture.user_data = &consumed;
    }
    Bytes::Writer writer(EncodedCapacity(whole_), std::move(output_));
    return EncodeWebp(picture, config, writer, history_, written_);
  }

 private:
  const raw_ptr<WindowedBitmap> bitmap_;
  const SkPixmap whole_;
  const bool opaque_;
  const int quality_;
  base::File output_;
  const raw_ptr<WebpHistory> history_;
  int row_ = 0;
  std::vector<uint8_t> row_buffer_;
};

base::expected<std::unique_ptr<RowEncoder>, std::string> MakeRowEncoder(
    WindowedBitmap& bitmap,
    const ScreenshotRequest& request,
    bool opaque,
    int quality,
    base::File output,
    ImageBuffers& buffers) {
  // PNG, JPEG and lossy WebP only need the image description here. Each block
  // supplies its pixels. Mark the pixmap opaque when promised so that PNG
  // writes RGB and WebP can skip the alpha plane.
  SkPixmap whole = bitmap.pixmap();
  if (opaque) {
    whole.reset(whole.info().makeAlphaType(kOpaque_SkAlphaType), whole.addr(),
                whole.rowBytes());
  }
  if (request.type == "png") {
    return PngBlockEncoder::Make(whole, opaque, std::move(output), buffers.blocks.get());
  }
  if (request.type == "jpeg") {
    return JpegRowEncoder::Make(whole, quality, std::move(output), buffers.blocks.get());
  }
  if (request.type == "webp") {
    // quality 100 is lossless, as it is for gfx::WebpCodec.
    if (quality >= 100) {
      return std::unique_ptr<RowEncoder>(std::make_unique<WebpLosslessRowEncoder>(
          bitmap, whole, opaque, quality, std::move(output), buffers.webp.get()));
    }
    return WebpLossyRowEncoder::Make(whole, opaque, quality,
                                     std::move(output), buffers.webp.get());
  }
  return base::unexpected("unsupported image type: " + request.type);
}

// Whether anything in `buffer` reads pixels other than the one it writes:
// filters, shadows and loopers, in the ops themselves or in records nested in
// them. A record without any can be rastered in strips that meet exactly; one
// with them needs the strips to overlap.
// How far outside the pixel it writes one filter reaches, in the space the
// filter is described in.
//
// Asked of a single pixel, so what comes back is the spread itself rather than
// the spread of anything in particular. A filter with unbounded output -- a
// colour filter over the whole plane -- answers with something enormous, which
// the caller clamps; it is not wrong, it just is not a margin anyone can pay.
float FilterOutset(const cc::PaintFilter* filter) {
  if (!filter) {
    return 0;
  }
  const SkIRect spread =
      filter->MapRect(SkIRect::MakeWH(1, 1), /*ctm=*/nullptr,
                      cc::PaintFilter::MapDirection::kForward_MapDirection);
  if (spread.isEmpty()) {
    return 0;
  }
  const int outset = std::max({-spread.top(), spread.bottom() - 1,
                               -spread.left(), spread.right() - 1, 0});
  return static_cast<float>(outset);
}

// A rotated backdrop samples an axis-aligned snapshot in device space. If
// the strip clips that snapshot, its local resampling grid can change even
// away from the clip. Replay only the matrix stack, and only for lists that
// actually read a backdrop. No layer, image or clip needs to be rastered.
void ExpandBackdropReach(const cc::PaintOpBuffer& buffer,
                         SkNoDrawCanvas& canvas,
                         const cc::PlaybackParams& params,
                         float& reach) {
  for (const cc::PaintOp& op : cc::PaintOpBuffer::Iterator(buffer)) {
    switch (op.GetType()) {
      case cc::PaintOpType::kSaveLayerFilters: {
        const auto& layer = static_cast<const cc::SaveLayerFiltersOp&>(op);
        if (layer.backdrop_filter) {
          const SkMatrix& m = canvas.getTotalMatrix();
          const float radius = FilterOutset(layer.backdrop_filter.get());
          float rows = radius * (std::abs(m.getSkewY()) +
                                 std::abs(m.getScaleY()));
          if (m.hasPerspective() || !std::isfinite(rows)) {
            rows = SK_ScalarInfinity;
          } else if (!m.isScaleTranslate() && radius > 0) {
            rows += layer.bounds.isFinite() ? m.mapRect(layer.bounds).height()
                                            : SK_ScalarInfinity;
          } else if (std::abs(m.getScaleY()) > 1) {
            // Scaling can make adjacent backdrops overlap. Allow the
            // enlarged kernel to sample the filtered neighbour as well.
            rows *= 2;
          }
          reach = std::max(reach, rows);
        }
        [[fallthrough]];
      }
      case cc::PaintOpType::kSaveLayer:
      case cc::PaintOpType::kSaveLayerAlpha:
      case cc::PaintOpType::kSave:
        canvas.save();
        break;
      case cc::PaintOpType::kRestore:
      case cc::PaintOpType::kConcat:
      case cc::PaintOpType::kRotate:
      case cc::PaintOpType::kScale:
      case cc::PaintOpType::kSetMatrix:
      case cc::PaintOpType::kTranslate:
        op.Raster(&canvas, params);
        break;
      case cc::PaintOpType::kDrawRecord: {
        const auto& draw = static_cast<const cc::DrawRecordOp&>(op);
        SkAutoCanvasRestore scope(&canvas, draw.local_ctm);
        if (draw.local_ctm) {
          const cc::PlaybackParams local(nullptr, canvas.getLocalToDevice());
          ExpandBackdropReach(draw.record.buffer(), canvas, local, reach);
        } else {
          ExpandBackdropReach(draw.record.buffer(), canvas, params, reach);
        }
        break;
      }
      default:
        break;
    }
  }
}

// How far outside the pixel it writes the widest effect in `buffer` reaches,
// in the buffer's own coordinates. Zero when nothing in it reaches at all,
// which is the common case and the one that needs no margin.
//
// Two different things are being counted. An op that samples the canvas
// around what it writes -- a blur, a backdrop filter -- samples nothing where
// a strip's clip cut its input off. And an op drawn through a looper, which
// is how a box-shadow and a text-shadow are drawn, is culled by cc together
// with the shape it decorates: an SkPaint has no looper, so the fast bounds
// the cull is computed from are the shape's alone and a shadow reaching into
// the strip from a shape above it is dropped. Rows rastered and thrown away
// answer both.
struct PaintReach {
  float content = 0;
  float backdrop = 0;
  bool reads_back = false;
};

void ReadAroundExtent(const cc::PaintOpBuffer& buffer, PaintReach& reach) {
  for (const cc::PaintOp& op : cc::PaintOpBuffer::Iterator(buffer)) {
    switch (op.GetType()) {
      case cc::PaintOpType::kSaveLayerFilters: {
        const auto& save_layer = static_cast<const cc::SaveLayerFiltersOp&>(op);
        if (save_layer.backdrop_filter) {
          reach.reads_back = true;
          reach.backdrop = std::max(
              reach.backdrop, FilterOutset(save_layer.backdrop_filter.get()));
        }
        for (const sk_sp<cc::PaintFilter>& filter : save_layer.filters) {
          reach.content = std::max(reach.content, FilterOutset(filter.get()));
        }
        break;
      }
      case cc::PaintOpType::kDrawRecord:
        ReadAroundExtent(static_cast<const cc::DrawRecordOp&>(op).record.buffer(),
                         reach);
        break;
      case cc::PaintOpType::kDrawScrollingContents:
        reach.reads_back = true;
        break;
      default:
        break;
    }
    if (!op.IsPaintOpWithFlags()) {
      continue;
    }
    const cc::PaintFlags& flags =
        static_cast<const cc::PaintOpWithFlags&>(op).flags;
    reach.content = std::max(reach.content,
                             FilterOutset(flags.getImageFilter().get()));
    if (const sk_sp<cc::DrawLooper>& looper = flags.getLooper()) {
      reach.content = std::max(reach.content, looper->MaxOutset());
    }
    if (const cc::PaintShader* shader = flags.getShader();
        shader &&
        shader->shader_type() == cc::PaintShader::Type::kPaintRecord &&
        shader->paint_record()) {
      ReadAroundExtent(shader->paint_record()->buffer(), reach);
    }
  }
}

// Full WebP and JPEG decodes use SkPixmap::scalePixels. For an odd
// dimension that shader quantizes subpixel coordinates before interpolation.
// Keep the same Skia stage, translating only the row origin into a two-row
// buffer. The historical PNG scanline path uses floating-point filtering.
class SkiaRowFilter {
 public:
  SkiaRowFilter(SkISize from, SkISize to, std::vector<uint32_t>& rows,
                base::span<uint32_t> dst)
      : inverse_y_(InverseScale(from.height(), to.height())),
        matrix_{InverseScale(from.width(), to.width()), 0, 0, 0} {
    rows.resize(static_cast<size_t>(from.width()) * 2);
    src_.pixels = rows.data();
    src_.width = static_cast<float>(from.width());
    src_.height = 2;
    src_.stride = from.width();
    dst_ = {dst.data(), to.width()};
    pipeline_.append(SkRasterPipelineOp::seed_shader);
    pipeline_.append(SkRasterPipelineOp::matrix_scale_translate, matrix_.data());
    pipeline_.append(SkRasterPipelineOp::bilerp_clamp_8888, &src_);
    pipeline_.append(SkRasterPipelineOp::store_8888, &dst_);
  }

  int FirstRow(int y) {
    // Match the 16.16 coordinate in bilerp_clamp_8888 before rebasing.
    // Both decoders use this path only within the 16.16 coordinate range.
    const float pos = (static_cast<float>(y) + 0.5f) * inverse_y_;
    const int fixed = static_cast<int>(pos * 65536.f + 0.5f) - 32768;
    matrix_[3] = 0.5f + static_cast<float>(fixed & 65535) / 65536.f;
    return fixed >> 16;
  }

  void Filter() const {
    pipeline_.run(0, 0, static_cast<size_t>(dst_.stride), 1);
  }

 private:
  static float InverseScale(int from, int to) {
    return 1.f / (static_cast<float>(to) / static_cast<float>(from));
  }

  const float inverse_y_;
  std::array<float, 4> matrix_;
  SkRasterPipelineContexts::GatherCtx src_{};
  SkRasterPipelineContexts::MemoryCtx dst_{};
  SkRasterPipeline_<512> pipeline_;
};

// One level of downscaling, fed a source row at a time, computing what
// SkPixmap::scalePixels(kLinear) computes for the same sizes: each output
// pixel samples the source at ((x + 0.5) * sw / dw - 0.5,
// (y + 0.5) * sh / dh - 0.5) and blends the four neighbours, edges clamped.
// The linear sampler takes a pair of rows. Keep the first one while the
// decoder supplies its neighbour. Even dimensions use exact box averages.
class RowDownscaler {
 public:
  using Sink = base::RepeatingCallback<void(base::span<const uint32_t>)>;

  RowDownscaler(SkISize from, SkISize to, Sink sink, bool match_skia)
      : from_(from),
        sink_(std::move(sink)),
        prev_(static_cast<size_t>(from.width())),
        out_(static_cast<size_t>(to.width())) {
    CHECK_EQ(from.width() / 2, to.width());
    CHECK_EQ(from.height() / 2, to.height());
    if (IsExactHalf()) {
      return;
    }
    if (match_skia) {
      skia_filter_ = std::make_unique<SkiaRowFilter>(from, to, prev_, out_);
      return;
    }
    const double step = static_cast<double>(from.width()) / to.width();
    samples_.reserve(out_.size());
    for (int x = 0; x < to.width(); ++x) {
      const double s = (x + 0.5) * step - 0.5;
      const int i = static_cast<int>(std::floor(s));
      samples_.push_back({static_cast<unsigned>(i), static_cast<float>(s - i)});
    }
  }

  // Borrow both rows while they are live in the decoder's batch. Only
  // the last unpaired row needs to survive until the next batch.
  void PushRows(base::span<const uint32_t> batch) {
    const size_t width = static_cast<size_t>(from_.width());
    if (IsExactHalf()) {
      if ((rows_ & 1) != 0 && !batch.empty()) {
        PushRow(batch.take_first(width));
      }
      while (batch.size() >= 2 * width) {
        auto first = batch.take_first(width);
        AveragePairs(first, batch.take_first(width));
        rows_ += 2;
        sink_.Run(out_);
        ++next_y_;
      }
    }
    while (!batch.empty()) {
      PushRow(batch.take_first(width));
    }
  }

  void PushRow(base::span<const uint32_t> row) {
    CHECK_EQ(row.size(), static_cast<size_t>(from_.width()));
    // A level is always floor(size / 2), so the pairs of source rows
    // never overlap. Copy only the first one; the second is live here.
    const int y = rows_++;
    if (IsExactHalf()) {
      if ((y & 1) == 0) {
        std::ranges::copy(row, prev_.begin());
        return;
      }
      AveragePairs(prev_, row);
    } else if (skia_filter_) {
      const int first = skia_filter_->FirstRow(next_y_);
      if (y < first) {
        return;
      }
      if (y == first) {
        std::ranges::copy(row, prev_.begin());
        return;
      }
      CHECK_EQ(y, first + 1);
      std::ranges::copy(row, base::span(prev_).last(row.size()).begin());
      skia_filter_->Filter();
    } else {
      const double step =
          static_cast<double>(from_.height()) / (from_.height() / 2);
      const double s = (next_y_ + 0.5) * step - 0.5;
      const int i = static_cast<int>(std::floor(s));
      if (y < i) {
        return;
      }
      if (y == i) {
        std::ranges::copy(row, prev_.begin());
        return;
      }
      CHECK_EQ(y, i + 1);
      Resample(row, static_cast<float>(s - i));
    }
    sink_.Run(out_);
    ++next_y_;
  }

 private:
  bool IsExactHalf() const {
    return ((from_.width() | from_.height()) & 1) == 0;
  }

  // At an exact half, the original two lerps give (a+b+c+d+2)/4
  // in every channel. The sum fits in ten bits. Use the spare byte as
  // carry space to compute two channels together without a shuffle.
  void AveragePairs(base::span<const uint32_t> top,
                    base::span<const uint32_t> bottom) {
    constexpr uint32_t kMask = 0x00ff00ff;
    const auto average = [](uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
      return (((a & kMask) + (b & kMask) + (c & kMask) + (d & kMask) +
               0x00020002) >>
              2) &
             kMask;
    };
    const uint32_t* first = top.data();
    const uint32_t* second = bottom.data();
    uint32_t* dst = out_.data();
    // SAFETY: PushRows slices at the source width and PushRow checks it.
    // This branch requires a source exactly twice the output width.
    const size_t count = out_.size();
    size_t x = 0;
    UNSAFE_BUFFERS({
#if defined(__clang__)
      using Block = uint8_t __attribute__((vector_size(16)));
      using Sums = uint16_t __attribute__((vector_size(16)));
      using Pair = uint8_t __attribute__((vector_size(8)));
      auto sum = [](Block rect) {
        Pair a = __builtin_shufflevector(rect, rect, 0, 1, 2, 3, 8, 9, 10, 11);
        Pair b =
            __builtin_shufflevector(rect, rect, 4, 5, 6, 7, 12, 13, 14, 15);
        return __builtin_convertvector(a, Sums) +
               __builtin_convertvector(b, Sums);
      };
      for (; x + 2 <= count; x += 2) {
        Block a;
        Block b;
        std::memcpy(&a, first + x * 2, sizeof(a));
        std::memcpy(&b, second + x * 2, sizeof(b));
        const Sums rounded = (sum(a) + sum(b) + 2) >> 2;
        const Pair pair = __builtin_convertvector(rounded, Pair);
        std::memcpy(dst + x, &pair, sizeof(pair));
      }
#endif
      for (; x < count; ++x) {
        const uint32_t a = first[x * 2];
        const uint32_t b = first[x * 2 + 1];
        const uint32_t c = second[x * 2];
        const uint32_t d = second[x * 2 + 1];
        dst[x] = average(a, b, c, d) |
                 (average(a >> 8, b >> 8, c >> 8, d >> 8) << 8);
      }
    });
  }

  void Resample(base::span<const uint32_t> row, float ty) {
#if defined(__clang__)
    using Channels = uint8_t __attribute__((ext_vector_type(4)));
    using Pixel = float __attribute__((ext_vector_type(4)));
    const auto unpack = [](uint32_t argb) {
      return __builtin_convertvector(std::bit_cast<Channels>(argb), Pixel);
    };
    const auto lerp = [](Pixel p, Pixel q, float t) { return p + (q - p) * t; };
    for (size_t x = 0; x < out_.size(); ++x) {
      const auto [i, tx] = samples_[x];
      const Pixel top = lerp(unpack(prev_[i]), unpack(prev_[i + 1]), tx);
      const Pixel bottom = lerp(unpack(row[i]), unpack(row[i + 1]), tx);
      const Pixel px = lerp(top, bottom, ty) + 0.5f;
      out_[x] = std::bit_cast<uint32_t>(__builtin_convertvector(px, Channels));
    }
#else
    const auto channel = [](uint32_t px, int shift) {
      return static_cast<float>((px >> shift) & 0xff);
    };
    const auto lerp = [](float p, float q, float t) {
      return p + (q - p) * t;
    };
    for (size_t x = 0; x < out_.size(); ++x) {
      const auto [i, tx] = samples_[x];
      const uint32_t a0 = prev_[i];
      const uint32_t a1 = prev_[i + 1];
      const uint32_t b0 = row[i];
      const uint32_t b1 = row[i + 1];
      uint32_t px = 0;
      for (int shift = 0; shift < 32; shift += 8) {
        const float top = lerp(channel(a0, shift), channel(a1, shift), tx);
        const float bottom = lerp(channel(b0, shift), channel(b1, shift), tx);
        const float v = lerp(top, bottom, ty);
        px |= static_cast<uint32_t>(v + 0.5f) << shift;
      }
      out_[x] = px;
    }
#endif
  }

  struct Sample {
    unsigned index;
    float fraction;
  };
  const SkISize from_;
  const Sink sink_;
  std::vector<uint32_t> prev_;
  std::vector<uint32_t> out_;
  std::vector<Sample> samples_;
  std::unique_ptr<SkiaRowFilter> skia_filter_;
  int rows_ = 0;
  int next_y_ = 0;
};

std::unique_ptr<SkCodec> StartPngRows(const cc::PaintImage& image,
                                      const SkImageInfo& full) {
  std::unique_ptr<SkStream> stream = image.GetEncodedDataStream();
  std::array<uint8_t, 33> header;
  if (!stream || stream->read(header.data(), header.size()) != header.size() ||
      !SkPngRustDecoder::IsPng(header.data(), header.size())) {
    return nullptr;
  }
  const base::span<const uint8_t> bytes(header);
  // IHDR is always the first chunk: 8 bytes of signature, 4 of length, 4 of
  // type, 13 of data whose last byte is the interlace method.
  if (bytes.subspan(12u, 4u) != base::as_byte_span(std::string_view("IHDR")) ||
      bytes[28] != 0 || !stream->rewind()) {
    return nullptr;
  }
  SkCodec::Result result = SkCodec::kSuccess;
  std::unique_ptr<SkCodec> codec =
      SkPngRustDecoder::Decode(std::move(stream), &result);
  if (!codec || codec->dimensions() != full.dimensions()) {
    return nullptr;
  }
  if (codec->startScanlineDecode(full) != SkCodec::kSuccess) {
    return nullptr;
  }
  return codec;
}

// Blink keeps the original dimensions for a JPEG ending in a partial MCU.
// A scaled IDCT could mix padding into the last row or column. Decode at
// full resolution into the existing row filter, without a full-size bitmap.
bool CanStreamJpeg(const cc::PaintImage& image,
                   const cc::ImageHeaderMetadata& header,
                   const SkImageInfo& full) {
  static const bool enabled = EnvInt("SHOT_STREAM_JPEG", 1) != 0;
  return enabled && header.jpeg_is_progressive.has_value() &&
         !header.has_embedded_color_profile &&
         header.yuv_subsampling != cc::YUVSubsampling::kUnknown &&
         image.completion_state() == cc::PaintImage::CompletionState::kDone &&
         image.FrameCount() == 1 && image.width() == full.width() &&
         image.height() == full.height() && full.width() <= 32767 &&
         full.height() <= 32767;
}

bool FeedProgressiveRows(const cc::PaintImage& image,
                         const SkImageInfo& full,
                         RowDownscaler& first) {
  sk_sp<SkImage> source = image.GetSwSkImage();
  sk_sp<const SkData> data = source ? source->refEncodedData() : nullptr;
  if (!data) {
    return false;
  }
  // Match Blink's RGB conversion for untagged YCbCr. The progressive
  // reader validates dimensions and scans before and during the decode.
  jpeg_decompress_struct params{};
  params.image_width = params.output_width = static_cast<JDIMENSION>(full.width());
  params.image_height = params.output_height = static_cast<JDIMENSION>(full.height());
  params.jpeg_color_space = JCS_YCbCr;
  params.out_color_space = SK_B32_SHIFT ? JCS_EXT_RGBA : JCS_EXT_BGRA;
  params.scale_num = params.scale_denom = 8;
  params.dct_method = JDCT_ISLOW;
  params.do_fancy_upsampling = TRUE;

  struct Batch {
    raw_ptr<RowDownscaler> stage;
    base::HeapArray<uint32_t> rows;
  } batch{&first, base::HeapArray<uint32_t>::Uninit(
                      static_cast<size_t>(full.width()) * 2)};
  return ShotJpegReadProgressiveBatches(
      data->bytes(), data->size(), &params,
      base::as_writable_byte_span(batch.rows).data(), full.minRowBytes(),
      [](void* context, unsigned count) {
        Batch& b = *static_cast<Batch*>(context);
        b.stage->PushRows(b.rows.as_span().first(b.rows.size() / 2 * count));
      },
      &batch);
}

std::unique_ptr<SkCodec> StartJpegRows(const cc::PaintImage& image,
                                       const SkImageInfo& full) {
  auto stream = image.GetEncodedDataStream();
  if (!stream) {
    return nullptr;
  }
  SkCodec::Result result;
  auto codec = SkJpegDecoder::Decode(std::move(stream), &result);
  if (!codec || codec->dimensions() != full.dimensions() ||
      codec->getICCProfile() ||
      codec->startScanlineDecode(full) != SkCodec::kSuccess) {
    return nullptr;
  }
  return codec;
}

bool FeedCodecRows(SkCodec& codec,
                   const SkImageInfo& full,
                   RowDownscaler& first) {
  // Reuse about 32 KiB instead of committing and decommitting each
  // megabyte of the original image. No address space for a full bitmap.
  const size_t width = static_cast<size_t>(full.width());
  const int batch =
      std::max(1, static_cast<int>((32u << 10) / full.minRowBytes()));
  auto rows =
      base::HeapArray<uint32_t>::Uninit(width * static_cast<size_t>(batch));
  int fed = 0;
  while (fed < full.height()) {
    const int count = std::min(batch, full.height() - fed);
    if (codec.getScanlines(rows.data(), count, full.minRowBytes()) != count) {
      return false;
    }
    first.PushRows(rows.as_span().first(static_cast<size_t>(count) * width));
    fed += count;
  }
  return true;
}

// Use Blink's frame selection and premultiplication mode. An embedded
// profile can require a per-pixel color transform before scaling, and an
// animation needs frame composition. Leave both to the normal decoder.
bool FeedWebpRows(const cc::PaintImage& image,
                  const SkImageInfo& full,
                  RowDownscaler& first) {
  if (image.completion_state() != cc::PaintImage::CompletionState::kDone ||
      image.FrameCount() != 1 || image.width() != full.width() ||
      image.height() != full.height()) {
    return false;
  }
  sk_sp<SkImage> source = image.GetSwSkImage();
  sk_sp<const SkData> data = source ? source->refEncodedData() : nullptr;
  if (!data) {
    return false;
  }
  const WebPData encoded{data->bytes(), data->size()};
  std::unique_ptr<WebPDemuxer, decltype(&WebPDemuxDelete)> demux(
      WebPDemux(&encoded), WebPDemuxDelete);
  if (!demux) {
    return false;
  }
  const uint32_t flags = WebPDemuxGetI(demux.get(), WEBP_FF_FORMAT_FLAGS);
  WebPIterator frame;
  if ((flags & (ANIMATION_FLAG | ICCP_FLAG)) ||
      !WebPDemuxGetFrame(demux.get(), 1, &frame)) {
    return false;
  }
  const bool alpha = (flags & ALPHA_FLAG) != 0;
#if SK_B32_SHIFT
  const WEBP_CSP_MODE mode = alpha ? MODE_rgbA : MODE_RGBA;
#else
  const WEBP_CSP_MODE mode = alpha ? MODE_bgrA : MODE_BGRA;
#endif
  const WebPRowOutput rows{
      full.width(), full.height(), &first,
      [](void* context, const uint8_t* pixels, int width, int count) {
        // SAFETY: WebPDecodeRows checks the frame dimensions and supplies
        // count tightly packed, aligned N32 rows in its live output buffer.
        const size_t columns = static_cast<size_t>(width);
        auto batch = UNSAFE_BUFFERS(base::span(
            reinterpret_cast<const uint32_t*>(pixels),
            columns * static_cast<size_t>(count)));
        static_cast<RowDownscaler*>(context)->PushRows(batch);
      }};
  const bool ok = frame.complete && !frame.x_offset && !frame.y_offset &&
                  frame.width == full.width() && frame.height == full.height() &&
                  WebPDecodeRows(frame.fragment.bytes, frame.fragment.size, mode,
                                 &rows);
  WebPDemuxReleaseIterator(&frame);
  return ok;
}

// Decode a static image into a chain of exact halvings.
// Only the final level and a small batch of full-width rows are materialized.
// Keep JPEG's native scaled decode when available. Adam7 requires more passes.
std::optional<SkBitmap> DecodeStreaming(const cc::PaintImage& image,
                                       const SkImageInfo& full,
                                       const SkISize& target) {
  if (image.animation_type() != cc::PaintImage::AnimationType::kStatic ||
      full.width() / 2 < target.width() || full.height() / 2 < target.height()) {
    return std::nullopt;
  }
  static const bool stream_webp = EnvInt("SHOT_STREAM_WEBP", 1) != 0;
  const cc::ImageHeaderMetadata* header = image.GetImageHeaderMetadata();
  const bool webp = header && header->image_type == cc::ImageType::kWEBP;
  const bool jpeg = header && header->image_type == cc::ImageType::kJPEG;
  if (jpeg && !CanStreamJpeg(image, *header, full)) {
    return std::nullopt;
  }
  const bool progressive = jpeg && *header->jpeg_is_progressive;
  std::unique_ptr<SkCodec> codec;
  if (webp) {
    if (!stream_webp) {
      return std::nullopt;
    }
  } else if (!progressive) {
    if (jpeg) {
      codec = StartJpegRows(image, full);
    } else if (StreamPngEnabled()) {
      codec = StartPngRows(image, full);
    }
    if (!codec) {
      return std::nullopt;
    }
  }
  // The levels Decode()'s loop would halve through before its final,
  // fractional step.
  std::vector<SkISize> sizes = {full.dimensions()};
  while ((sizes.back().width() >> 1) >= target.width() &&
         (sizes.back().height() >> 1) >= target.height() &&
         (sizes.back().width() > target.width() ||
          sizes.back().height() > target.height())) {
    sizes.push_back(SkISize::Make(sizes.back().width() >> 1,
                                  sizes.back().height() >> 1));
  }
  if (sizes.size() < 2) {
    return std::nullopt;
  }
  SkBitmap out;
  if (!out.tryAllocPixels(full.makeDimensions(sizes.back()))) {
    return std::nullopt;
  }

  // The chain, built from the last level back so each stage can be handed the
  // next one's sink.
  int out_row = 0;
  RowDownscaler::Sink next = base::BindRepeating(
      [](SkBitmap* out, int* row, base::span<const uint32_t> pixels) {
        // SAFETY: `out` is `pixels.size()` pixels wide and `*row` counts the
        // rows delivered so far, which the last stage bounds by its height.
        std::ranges::copy(pixels, UNSAFE_BUFFERS(base::span(
                                      out->getAddr32(0, *row), pixels.size()))
                                      .begin());
        ++*row;
      },
      &out, &out_row);
  std::vector<std::unique_ptr<RowDownscaler>> stages(sizes.size() - 1);
  for (size_t level = stages.size(); level-- > 0;) {
    stages[level] = std::make_unique<RowDownscaler>(
        sizes[level], sizes[level + 1], next, webp || jpeg);
    next = base::BindRepeating(&RowDownscaler::PushRow,
                               base::Unretained(stages[level].get()));
  }

  bool ok;
  if (webp) {
    ok = FeedWebpRows(image, full, *stages.front());
  } else if (progressive) {
    ok = FeedProgressiveRows(image, full, *stages.front());
  } else {
    ok = FeedCodecRows(*codec, full, *stages.front());
  }
  if (!ok || out_row != out.height()) {
    return std::nullopt;
  }
  return out;
}

using ThumbnailHistory = ImageBuffers::ThumbnailHistory;

// Hash the bytes the image decoder actually received. Checking a path or
// reopening the URL would miss changes, redirects and access checks.
std::optional<ThumbnailHistory::Key> ThumbnailKey(
    const cc::PaintImage& image,
    SkISize decode_size,
    SkISize target,
    base::span<const ThumbnailHistory::Item> previous) {
  if (target.width() > image.width() / 2 ||
      target.height() > image.height() / 2 ||
      static_cast<int64_t>(image.width()) * image.height() < 512 * 1024 ||
      SkImageInfo::MakeN32Premul(target).computeMinByteSize() >
          ThumbnailHistory::kMaxBytes ||
      image.completion_state() != cc::PaintImage::CompletionState::kDone ||
      image.animation_type() != cc::PaintImage::AnimationType::kStatic ||
      image.FrameCount() != 1) {
    return std::nullopt;
  }
  const cc::ImageHeaderMetadata* header = image.GetImageHeaderMetadata();
  if (!header || (header->image_type != cc::ImageType::kPNG &&
                  header->image_type != cc::ImageType::kJPEG &&
                  header->image_type != cc::ImageType::kWEBP)) {
    return std::nullopt;
  }
  std::unique_ptr<SkStream> stream = image.GetEncodedDataStream();
  if (!stream || !stream->hasLength() || !stream->getLength() ||
      stream->getLength() > 64u << 20) {
    return std::nullopt;
  }
  ThumbnailHistory::Key key{image.GetSkImageInfo(), decode_size, target,
                            stream->getLength(), std::nullopt};
  // A reduction of at least eight per dimension can cost hundreds of
  // milliseconds. Admit small results immediately when hashing touches at
  // most 1/32 as many bytes as the decoder would need to produce in N32.
  const uint64_t decoded_pixels =
      static_cast<uint64_t>(decode_size.width()) *
      static_cast<uint64_t>(decode_size.height());
  const bool cheap_to_keep =
      target.width() <= decode_size.width() / 8 &&
      target.height() <= decode_size.height() / 8 &&
      SkImageInfo::MakeN32Premul(target).computeMinByteSize() <=
          ThumbnailHistory::kMaxBytes / 4 &&
      key.length <= decoded_pixels / 8;
  if (!cheap_to_keep && std::ranges::none_of(previous, [&](const auto& item) {
        if (item.key.length != key.length || item.key.target != target ||
            item.key.source.dimensions() != key.source.dimensions()) {
          return false;
        }
        // A noisy, lightly compressed image can decode faster than a
        // complete SHA-256 pass. Budget a millisecond per MB of input.
        return item.priority * static_cast<double>(item.bytes) >=
               static_cast<double>(key.length) / 1000.0;
      })) {
    return key;
  }
  crypto::hash::Hasher hash(crypto::hash::kSha256);
  std::array<uint8_t, 8192> buffer;
  for (size_t left = stream->getLength(); left;) {
    const size_t n = std::min(left, buffer.size());
    if (stream->read(buffer.data(), n) != n) {
      return std::nullopt;
    }
    hash.Update(base::span(buffer).first(n));
    left -= n;
  }
  hash.Finish(key.digest.emplace());
  return key;
}

// The images a slice draws, decoded once each at the size they are drawn at
// and held only while a strip that draws them is still to come.
//
// This is the part of cc's software image decode cache a screenshot needs.
// Without it every strip that touches an image asks skia for the pixels,
// skia decodes the whole image at its full size, and its cache keeps it for
// as long as it likes -- a page of thirty photographs held 265 MB of decoded
// pixels until the capture was over.
class DecodedImages final : public cc::ImageProvider {
 public:
  DecodedImages(ImageStreamStats* stats, ThumbnailHistory* thumbnails)
      : stats_(stats),
        thumbnails_(thumbnails),
        previous_(thumbnails ? std::exchange(thumbnails->items, {})
                             : std::vector<ThumbnailHistory::Item>()) {}
  ~DecodedImages() override = default;

  // The last strip that draws each image. An image not listed is kept until
  // `fallback`. `encoded_sources` holds a PaintImage per drawn image whose
  // compressed bytes may go once that strip is encoded; the caller leaves out
  // the images a later slice still draws.
  void SetLastStrips(base::flat_map<cc::PaintImage::Id, int> last_strips,
                     int fallback,
                     std::map<cc::PaintImage::Id, std::vector<cc::PaintImage>>
                         encoded_sources) {
    base::AutoLock lock(lock_);
    last_strips_ = std::move(last_strips);
    fallback_last_strip_ = fallback;
    encoded_sources_ = std::move(encoded_sources);
  }

  ScopedResult GetRasterContent(const cc::DrawImage& draw_image) override {
    const cc::PaintImage& image = draw_image.paint_image();
    if (!image.IsLazyGenerated()) {
      return ScopedResult(cc::DecodedDrawImage(
          image.GetSwSkImage(), nullptr, SkSize::Make(0, 0),
          SkSize::Make(1.f, 1.f), draw_image.filter_quality(), true));
    }

    // The size to decode to: the largest power-of-two reduction of the image
    // that is still at least as big as it is drawn -- cc's mip level. A JPEG
    // decodes straight to it; anything else decodes whole and is scaled down
    // once, so that what is held is the size that is drawn.
    const int full_width = image.width();
    const int full_height = image.height();
    int level = 0;
    if (draw_image.filter_quality() != cc::PaintFlags::FilterQuality::kNone &&
        draw_image.matrix_is_decomposable()) {
      const float sx = std::abs(draw_image.scale().width());
      const float sy = std::abs(draw_image.scale().height());
      while (level < 16 && (full_width >> (level + 1)) >= 1 &&
             (full_height >> (level + 1)) >= 1 &&
             static_cast<float>(full_width >> (level + 1)) >=
                 static_cast<float>(full_width) * sx &&
             static_cast<float>(full_height >> (level + 1)) >=
                 static_cast<float>(full_height) * sy) {
        ++level;
      }
    }
    const SkISize target = SkISize::Make(std::max(1, full_width >> level),
                                         std::max(1, full_height >> level));
    const Key key{image.stable_id(), draw_image.frame_index(), target.width(),
                  target.height()};

    base::AutoLock lock(lock_);
    Entry& entry = entries_[key];
    // Wait releases the map lock. Keep this entry alive until every waiter
    // has woken, even if the first reader has already finished its strip.
    ++entry.refs;
    while (entry.decoding) {
      cv_.Wait();
    }
    if (!entry.image && !entry.failed) {
      entry.decoding = true;
      Decoded decoded;
      {
        base::AutoUnlock unlock(lock_);
        decoded = Decode(image, draw_image.frame_index(), target);
      }
      entry.decoding = false;
      if (decoded.image) {
        entry.image = std::move(decoded.image);
        entry.scale_adjustment = decoded.scale_adjustment;
        entry.bytes = decoded.bytes;
        if (decoded.key) {
          thumbnails_->Consider(std::move(*decoded.key), entry.image,
                                entry.bytes, decoded.priority);
        }
        bytes_ += entry.bytes;
        stats_->peak_decoded_bytes =
            std::max(stats_->peak_decoded_bytes, bytes_);
      } else {
        entry.failed = true;
      }
      stats_->decode += decoded.elapsed;
      cv_.Broadcast();
    }
    if (!entry.image) {
      --entry.refs;
      return ScopedResult();
    }
    return ScopedResult(
        cc::DecodedDrawImage(entry.image, nullptr, SkSize::Make(0, 0),
                             entry.scale_adjustment,
                             draw_image.filter_quality(), true),
        base::BindOnce(&DecodedImages::Unref, base::Unretained(this), key));
  }

  // Strip `strip` and everything above it has been encoded, so an image
  // whose last strip that was can go.
  void StripEncoded(int strip) {
    std::vector<cc::PaintImage> sources_to_discard;
    {
      base::AutoLock lock(lock_);
      encoded_through_ = strip;
      for (auto it = entries_.begin(); it != entries_.end();) {
        if (it->second.refs == 0 && !it->second.decoding &&
            LastStrip(it->first.id) <= strip) {
          bytes_ -= it->second.bytes;
          it = entries_.erase(it);
        } else {
          ++it;
        }
      }
      for (auto it = encoded_sources_.begin();
           DiscardEncodedEnabled() && it != encoded_sources_.end();) {
        const cc::PaintImage::Id id = it->first;
        const bool decoded_pixels_remain = std::ranges::any_of(
            entries_, [id](const auto& pair) { return pair.first.id == id; });
        if (LastStrip(id) <= strip && !decoded_pixels_remain) {
          for (cc::PaintImage& image : it->second) {
            sources_to_discard.push_back(std::move(image));
          }
          it = encoded_sources_.erase(it);
        } else {
          ++it;
        }
      }
    }
    int discarded = 0;
    for (const cc::PaintImage& image : sources_to_discard) {
      discarded += image.DiscardEncodedData();
    }
    if (discarded) {
      // No reclaim here, though freed is not the same as returned and
      // PartitionAlloc does keep a freed slot span committed against the next
      // allocation of its size. Measured on a 46,000 px page in six tiles,
      // reclaiming after each strip that discarded something cost 475 ms of
      // 2700 and took one megabyte off the peak: the raster allocates strips
      // and decodes continuously, so the spans this hands back are wanted
      // again a few milliseconds later. The reclaim that pays for itself is
      // the one after the page is detached, where what is freed is not going
      // to be asked for again.
      if (ProfileEnabled()) {
        LOG(INFO) << "shot: discarded encoded data for " << discarded
                  << " image generator(s) after strip " << strip;
      }
    }
  }

 private:
  struct Key {
    cc::PaintImage::Id id;
    size_t frame;
    int width;
    int height;
    auto operator<=>(const Key&) const = default;
  };
  struct Entry {
    sk_sp<SkImage> image;
    SkSize scale_adjustment = SkSize::Make(1.f, 1.f);
    size_t bytes = 0;
    int refs = 0;
    bool decoding = false;
    bool failed = false;
  };
  struct Decoded {
    std::optional<ThumbnailHistory::Key> key;
    sk_sp<SkImage> image;
    SkSize scale_adjustment = SkSize::Make(1.f, 1.f);
    size_t bytes = 0;
    base::TimeDelta elapsed;
    double priority = 0;
  };

  int LastStrip(cc::PaintImage::Id id) const EXCLUSIVE_LOCKS_REQUIRED(lock_) {
    auto it = last_strips_.find(id);
    return it == last_strips_.end() ? fallback_last_strip_ : it->second;
  }

  Decoded Decode(const cc::PaintImage& image,
                 size_t frame_index,
                 const SkISize& target) const {
    Decoded result;
    const base::TimeTicks started = base::TimeTicks::Now();
    const SkISize decode_size = image.GetSupportedDecodeSize(target);
    result.scale_adjustment = SkSize::Make(
        static_cast<float>(target.width()) / static_cast<float>(image.width()),
        static_cast<float>(target.height()) /
            static_cast<float>(image.height()));
    if (thumbnails_ && frame_index == 0) {
      result.key = ThumbnailKey(image, decode_size, target, previous_);
      if (result.key && result.key->digest) {
        const auto it = std::ranges::find(previous_, *result.key,
                                          &ThumbnailHistory::Item::key);
        if (it != previous_.end() && it->image) {
          result.image = it->image;
          result.priority = it->priority;
          result.bytes = result.image->imageInfo().computeMinByteSize();
          result.elapsed = base::TimeTicks::Now() - started;
          return result;
        }
      }
    }
    const SkImageInfo info = SkImageInfo::MakeN32(
        decode_size.width(), decode_size.height(), kPremul_SkAlphaType,
        image.GetSkImageInfo().refColorSpace());
    SkBitmap bitmap;
    std::optional<SkBitmap> streamed =
        frame_index == 0 ? DecodeStreaming(image, info, target) : std::nullopt;
    if (streamed.has_value()) {
      bitmap = std::move(*streamed);
    } else {
      if (!bitmap.tryAllocPixels(info)) {
        LOG(WARNING) << "shot: could not allocate " << decode_size.width()
                     << "x" << decode_size.height() << " to decode an image";
        return result;
      }
      if (!image.Decode(bitmap.pixmap(), frame_index, cc::AuxImage::kDefault,
                        cc::PaintImage::kDefaultGeneratorClientId)) {
        LOG(WARNING) << "shot: an image failed to decode";
        return result;
      }
    }
    // Down to the target by halving, a level at a time. Each step is a
    // bilinear sample at exactly 0.5 -- a box filter over four pixels -- which
    // is what a mip level is, without asking skia for a whole mipmap chain
    // (a third of the image again) to get there.
    while (bitmap.width() > target.width() ||
           bitmap.height() > target.height()) {
      const SkISize next =
          SkISize::Make(std::max(target.width(), bitmap.width() >> 1),
                        std::max(target.height(), bitmap.height() >> 1));
      SkBitmap scaled;
      if (!scaled.tryAllocPixels(info.makeDimensions(next))) {
        LOG(WARNING) << "shot: could not allocate " << next.width() << "x"
                     << next.height() << " to scale an image";
        return result;
      }
      if (!bitmap.pixmap().scalePixels(
              scaled.pixmap(),
              SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kNone))) {
        LOG(WARNING) << "shot: an image failed to scale";
        return result;
      }
      bitmap = std::move(scaled);
    }
    if (image.GetAlphaType() == kOpaque_SkAlphaType) {
      bitmap.setAlphaType(kOpaque_SkAlphaType);
    }
    bitmap.setImmutable();
    result.image = SkImages::RasterFromBitmap(bitmap);
    result.bytes = bitmap.computeByteSize();
    result.elapsed = base::TimeTicks::Now() - started;
    if (result.key && result.bytes) {
      result.priority = result.elapsed.InMicrosecondsF() /
                        static_cast<double>(result.bytes);
    }
    return result;
  }

  void Unref(Key key) {
    base::AutoLock lock(lock_);
    auto it = entries_.find(key);
    if (it == entries_.end()) {
      return;
    }
    if (--it->second.refs == 0 && LastStrip(key.id) <= encoded_through_) {
      bytes_ -= it->second.bytes;
      entries_.erase(it);
    }
  }

  const raw_ptr<ImageStreamStats> stats_;
  const raw_ptr<ThumbnailHistory> thumbnails_;
  // Workers search the previous capture without holding the decode lock.
  // Only the next list is populated under the lock.
  const std::vector<ThumbnailHistory::Item> previous_;
  base::Lock lock_;
  base::ConditionVariable cv_{&lock_};
  std::map<Key, Entry> entries_ GUARDED_BY(lock_);
  base::flat_map<cc::PaintImage::Id, int> last_strips_ GUARDED_BY(lock_);
  std::map<cc::PaintImage::Id, std::vector<cc::PaintImage>> encoded_sources_
      GUARDED_BY(lock_);
  int fallback_last_strip_ GUARDED_BY(lock_) = 0;
  int encoded_through_ GUARDED_BY(lock_) = -1;
  size_t bytes_ GUARDED_BY(lock_) = 0;
};

// One slice's raster, shared between the threads that raster its strips and
// the thread that encodes them.
struct SliceJob {
  scoped_refptr<const cc::DisplayItemList> list;
  raw_ptr<DecodedImages> images = nullptr;
  raw_ptr<WindowedBitmap> bitmap = nullptr;
  SkSurfaceProps props;
  gfx::Rect cull_rect;
  double scale = 1.0;
  // Global device row represented by row zero of this output image.
  int device_origin = 0;
  // Image rows [first_row, first_row + rows) in strips of strip_rows.
  int first_row = 0;
  int rows = 0;
  int strip_rows = 0;
  int margin = 0;
  bool reads_back = false;
  int strips = 0;
  // When the slice began, for the per-strip profile line.
  base::TimeTicks started;
  // One kept strip surface per raster thread, indexed by the thread's slot;
  // null for a large capture, whose surfaces are made and freed with it.
  raw_ptr<std::vector<SkBitmap>> scratch_cache = nullptr;

  // The encoder, when it encodes blocks (RowEncoder::BlockAlignment): a
  // worker encodes its strip right after rastering it, into `blocks`, and
  // the owning thread appends the blocks in order. Null otherwise, and the
  // owning thread encodes each strip as it comes.
  raw_ptr<RowEncoder> block_encoder = nullptr;
  bool encode_from_scratch = false;
  bool one_strip_per_slot = false;
  // Optional permutation of direct-output strips. Output is always drained
  // in increasing row order, regardless of which worker starts a photo.
  std::vector<int> order;
  // Each worker wraps at most one scratch bitmap per slice, including
  // surfaces reused from the previous capture.
  std::atomic<size_t> scratch_bytes{0};

  int StripTop(int strip) const { return first_row + strip * strip_rows; }
  int StripBottom(int strip) const {
    return std::min(first_row + rows, StripTop(strip) + strip_rows);
  }

  base::Lock lock;
  // Exactly one owner drains completed strips in order. Workers wait only
  // for a slot in the lookahead window, never for each other's completion.
  base::ConditionVariable completed{&lock};
  base::ConditionVariable available{&lock};
  // Tasks below `allowed` may be taken; the encoder raises it as it frees
  // rows, which is what bounds the memory in flight.
  int next GUARDED_BY(lock) = 0;
  int allowed GUARDED_BY(lock) = 0;
  std::vector<uint8_t> done GUARDED_BY(lock);
  std::vector<std::unique_ptr<EncodedBlock>> blocks GUARDED_BY(lock);
  bool failed GUARDED_BY(lock) = false;
  std::string error GUARDED_BY(lock);
};

// The root background normally starts with save, a viewport clip and a
// record containing an opaque rectangle. Only skip clearing when the first
// selected record replaces every pixel in the clip before any other draw.
// A transform, partial clip, effect, or transparent fill loses that proof.
bool StartsWithSolidFill(const cc::PaintOpBuffer& buffer,
                         const SkMatrix& transform,
                         const SkRect& clip,
                         const std::vector<size_t>* offsets = nullptr) {
  for (const cc::PaintOp& op :
       cc::PaintOpBuffer::CompositeIterator(buffer, offsets)) {
    switch (op.GetType()) {
      case cc::PaintOpType::kSave:
        break;
      case cc::PaintOpType::kClipRect: {
        const auto& rect = static_cast<const cc::ClipRectOp&>(op);
        if (rect.op != SkClipOp::kIntersect ||
            !transform.mapRect(rect.rect).contains(clip)) {
          return false;
        }
        break;
      }
      case cc::PaintOpType::kDrawRecord:
        return StartsWithSolidFill(
            static_cast<const cc::DrawRecordOp&>(op).record.buffer(), transform,
            clip);
      case cc::PaintOpType::kDrawRect: {
        const auto& draw = static_cast<const cc::DrawRectOp&>(op);
        const auto& flags = draw.flags;
        return flags.CanConvertToCorePaintFlags() && flags.isOpaque() &&
               flags.getStyle() == cc::PaintFlags::kFill_Style &&
               (flags.getBlendMode() == SkBlendMode::kSrc ||
                flags.getBlendMode() == SkBlendMode::kSrcOver) &&
               transform.mapRect(draw.rect).contains(clip);
      }
      default:
        return false;
    }
  }
  return false;
}

void DrawSlice(const SliceJob& job, SkCanvas* canvas, int top) {
  canvas->translate(0.0f,
                    static_cast<float>(-top - job.device_origin));
  if (job.scale != 1.0) {
    canvas->scale(static_cast<float>(job.scale), static_cast<float>(job.scale));
  }
  if (job.cull_rect.x() != 0 || job.cull_rect.y() != 0) {
    canvas->translate(static_cast<float>(-job.cull_rect.x()),
                      static_cast<float>(-job.cull_rect.y()));
  }
  const auto& ops = job.list->paint_op_buffer();
  // Only consider the records selected for this strip. A background in
  // another slice cannot stand in for a clear here.
  const auto offsets = job.list->OffsetsOfOpsToRaster(canvas);
  if (offsets.empty() || !canvas->getTotalMatrix().isScaleTranslate() ||
      !StartsWithSolidFill(ops, canvas->getTotalMatrix(),
                           SkRect::Make(canvas->getDeviceClipBounds()),
                           &offsets)) {
    canvas->clear(SK_ColorTRANSPARENT);
  }
  job.list->RasterWithOffsets(canvas, cc::PlaybackParams(job.images), offsets);
}

// Shadows and filters need the original clip and device coordinates. A plain
// background fill cannot contribute to another row unless the page samples
// the backdrop. Limit just these writes to the rows going to the encoder,
// never the input to an offscreen layer or the clip used for culling.
class StripCanvas final : public SkCanvas {
 public:
  StripCanvas(const SkBitmap& bitmap, const SkSurfaceProps& props)
      : SkCanvas(bitmap, props), pixels_(bitmap.pixmap()) {}

  void SetOutput(const SkIRect& rows) { output_.setRect(rows); }
  const SkPixmap& pixels() const { return pixels_; }

 private:
  bool CanLimitFill(const SkPaint& paint) {
    return !output_.isEmpty() && !paint.getMaskFilter() &&
           !paint.getImageFilter() && !paint.getPathEffect() &&
           !output_.getBounds().contains(getDeviceClipBounds()) &&
           accessTopLayerPixels(nullptr, nullptr) == pixels_.addr();
  }

  void onDrawPaint(const SkPaint& paint) override {
    if (!CanLimitFill(paint)) {
      return SkCanvas::onDrawPaint(paint);
    }
    SkAutoCanvasRestore restore(this, true);
    clipRegion(output_);
    SkCanvas::onDrawPaint(paint);
  }

  void onDrawRect(const SkRect& bounds, const SkPaint& paint) override {
    if (paint.getStyle() != SkPaint::kFill_Style || !CanLimitFill(paint) ||
        !getTotalMatrix().isScaleTranslate() ||
        !getTotalMatrix().mapRect(bounds).contains(
            SkRect::Make(getDeviceClipBounds()))) {
      return SkCanvas::onDrawRect(bounds, paint);
    }
    SkAutoCanvasRestore restore(this, true);
    clipRegion(output_);
    SkCanvas::onDrawRect(bounds, paint);
  }

  const SkPixmap pixels_;
  SkRegion output_;
};

// Returns the strip's pixels, valid until the caller next uses `scratch`.
// Block encoders read the padded surface directly; other encoders need the
// rows copied into their shared bitmap. `reusable_scratch` keeps a small
// surface between captures.
base::expected<SkPixmap, std::string> RasterStrip(
    SliceJob& job,
    int strip,
    std::unique_ptr<StripCanvas>& scratch,
    SkBitmap* reusable_scratch) {
  const int y0 = job.StripTop(strip);
  const int y1 = job.StripBottom(strip);
  const SkPixmap& whole = job.bitmap->pixmap();
  SkPixmap target;
  if (!job.encode_from_scratch &&
      !whole.extractSubset(&target,
                           SkIRect::MakeLTRB(0, y0, whole.width(), y1))) {
    return base::unexpected("could not address the image's rows");
  }
  // Skia's ordered dither is an 8x8 pattern in surface coordinates. A tile's
  // row zero can represent a non-zero row of the full image, so pad the
  // scratch surface until its local row has the same phase as that global
  // device row. Otherwise independently rastered tiles can differ by one LSB
  // even when their CTM samples the same CSS coordinate.
  const int top = std::max(job.first_row, y0 - job.margin);
  const int bottom = std::min(job.first_row + job.rows, y1 + job.margin);
  const int phase = (job.device_origin + top) % kDitherPeriod;
  // The margin is rows rastered outside the strip, and the image's edge is
  // where there are none to raster. The one strip of a wide, short image --
  // more pixels than one strip's worth, fewer rows than one strip -- has no
  // rows outside it on either side, whatever the paint's reach, and is drawn
  // straight into the image like a page with no reach at all, not through a
  // surface padded by that reach, cleared, drawn and copied for nothing.
  if (!job.encode_from_scratch && top == y0 && bottom == y1 && phase == 0) {
    std::unique_ptr<SkCanvas> canvas = SkCanvas::MakeRasterDirect(
        target.info(), target.writable_addr(), target.rowBytes(), &job.props);
    if (!canvas) {
      return base::unexpected("could not draw on the image's rows");
    }
    DrawSlice(job, canvas.get(), y0);
    return target;
  }

  const int drawn_height = phase + bottom - top;
  if (!scratch) {
    // When a worker draws exactly one strip, the actual edges and dither
    // phase are known. Only a reused canvas has to fit an interior strip.
    const int height = job.one_strip_per_slot || job.strips == 1
                           ? drawn_height
                           : job.strip_rows + 2 * job.margin + kDitherPeriod - 1;
    const SkImageInfo info = whole.info().makeWH(whole.width(), height);
    if (reusable_scratch && info.computeMinByteSize() <= kRetainedScratchBytes) {
      if (reusable_scratch->info() != info || !reusable_scratch->getPixels()) {
        reusable_scratch->reset();
        if (!reusable_scratch->tryAllocPixelsFlags(
                info, SkBitmap::kZeroPixels_AllocFlag)) {
          return base::unexpected("could not allocate a strip surface");
        }
      }
      scratch = std::make_unique<StripCanvas>(*reusable_scratch, job.props);
    } else {
      if (reusable_scratch) {
        reusable_scratch->reset();
      }
      SkBitmap bitmap;
      if (!bitmap.tryAllocPixelsFlags(info, SkBitmap::kZeroPixels_AllocFlag)) {
        return base::unexpected("could not allocate a strip surface");
      }
      scratch = std::make_unique<StripCanvas>(bitmap, job.props);
    }
    job.scratch_bytes.fetch_add(info.computeMinByteSize(),
                                std::memory_order_relaxed);
  }
  SkCanvas* canvas = scratch.get();
  const SkPixmap& source = scratch->pixels();
  canvas->restoreToCount(1);
  canvas->resetMatrix();
  // Backdrop sampling clamps to the device bounds, not the clip. Letting
  // it see the unused bottom of a strip blends transparent or stale rows
  // into the edge. A view over the same storage needs no pixel copy.
  std::unique_ptr<SkCanvas> edge;
  if (job.reads_back && bottom == job.first_row + job.rows &&
      drawn_height < source.height()) {
    edge = SkCanvas::MakeRasterDirect(
        source.info().makeWH(whole.width(), drawn_height),
        source.writable_addr(), source.rowBytes(), &job.props);
    if (!edge) {
      return base::unexpected("could not draw on the strip edge");
    }
    canvas = edge.get();
  }
  if (!job.reads_back && job.margin > 0) {
    scratch->SetOutput(
        SkIRect::MakeXYWH(0, phase + y0 - top, whole.width(), y1 - y0));
  } else if (phase != 0 || (!edge && drawn_height < source.height())) {
    auto clear_band = [&](int first, int end) {
      if (first < end) {
        const SkIRect band = SkIRect::MakeLTRB(0, first, whole.width(), end);
        source.erase(SkColors::kTransparent, &band);
      }
    };
    clear_band(0, phase);
    if (!edge) {
      clear_band(drawn_height, source.height());
    }
  }
  canvas->save();
  canvas->clipRect(SkRect::MakeXYWH(
      0.0f, static_cast<float>(phase), static_cast<float>(whole.width()),
      static_cast<float>(bottom - top)));
  DrawSlice(job, canvas, top - phase);
  canvas->restore();
  if (job.encode_from_scratch) {
    if (!source.extractSubset(
            &target, SkIRect::MakeXYWH(0, phase + y0 - top, whole.width(),
                                      y1 - y0))) {
      return base::unexpected("could not address the strip's pixels");
    }
    return target;
  }
  // Same colour and alpha type on both sides, so this is a row copy.
  if (!source.readPixels(target.info(), target.writable_addr(),
                         target.rowBytes(), 0, phase + y0 - top)) {
    return base::unexpected("could not copy a strip into the image");
  }
  return target;
}

// The threads the strips are rastered on, kept rather than started for each
// capture. Starting a thread costs 50-100 us on Windows and joining it as
// much again; a 1280x720 page rasters in 1.5 ms, and three of each would have
// eaten what splitting it three ways saves. Between captures the threads
// block on the condition and cost nothing. They are never joined: the pool
// lives as long as the process, and the process's exit is what ends them.
class RasterPool {
 public:
  // Called once per thread of a batch, with that thread's slot, 0 upwards.
  using Work = base::RepeatingCallback<void(int slot)>;

  static RasterPool& Get() {
    static base::NoDestructor<RasterPool> pool;
    return *pool;
  }

  // Starts `work` on `count` threads. One batch at a time: Wait() for it
  // before starting the next.
  void Start(int count, Work work) {
#if BUILDFLAG(IS_ASMJS)
    // One thread, so no workers. Whoever waits for a strip rasters it; see
    // where AddSlice() consumes them.
    return;
#endif
    // Made outside the lock: a thread runs Loop() the moment it starts, and
    // Loop() takes the lock.
    while (threads_.size() < static_cast<size_t>(count)) {
      auto thread = std::make_unique<base::DelegateSimpleThread>(
          &worker_, "ShotRaster");
      thread->Start();
      threads_.push_back(std::move(thread));
    }
    base::AutoLock lock(lock_);
    CHECK_EQ(pending_, 0);
    CHECK_EQ(running_, 0);
    work_ = std::move(work);
    next_slot_ = 0;
    pending_ = count;
    wake_.Broadcast();
  }

  // Returns once every thread of the batch has returned from `work`.
  void Wait() {
    base::AutoLock lock(lock_);
    while (pending_ > 0 || running_ > 0) {
      done_.Wait();
    }
    work_.Reset();
  }

 private:
  friend class base::NoDestructor<RasterPool>;

  class Worker final : public base::DelegateSimpleThread::Delegate {
   public:
    explicit Worker(RasterPool* pool) : pool_(pool) {}
    void Run() override { pool_->Loop(); }

   private:
    const raw_ptr<RasterPool> pool_;
  };

  RasterPool() = default;

  void Loop() {
    base::AutoLock lock(lock_);
    for (;;) {
      while (pending_ == 0) {
        wake_.Wait();
      }
      const int slot = next_slot_++;
      --pending_;
      ++running_;
      Work work = work_;
      {
        base::AutoUnlock unlock(lock_);
        work.Run(slot);
      }
      if (--running_ == 0 && pending_ == 0) {
        done_.Signal();
      }
    }
  }

  Worker worker_{this};
  // Only ever grown, and only by Start(), on whichever thread is rastering:
  // the engine thread, or the renderer's raster lane for a capture handed to
  // it. Never both at once -- the renderer drains the lane before rastering
  // anywhere else (ShotRenderer::DrainRaster) -- and that wait orders one
  // thread's growth before the other's.
  std::vector<std::unique_ptr<base::DelegateSimpleThread>> threads_;
  base::Lock lock_;
  base::ConditionVariable wake_{&lock_};
  base::ConditionVariable done_{&lock_};
  Work work_ GUARDED_BY(lock_);
  int next_slot_ GUARDED_BY(lock_) = 0;
  int pending_ GUARDED_BY(lock_) = 0;
  int running_ GUARDED_BY(lock_) = 0;
};

class StripWorker {
 public:
  explicit StripWorker(SliceJob& job) : job_(job) {}

  // One thread's share of the strips: whichever are next until none are
  // left. `slot` picks the thread's kept scratch surface, if the job has any.
  void Run(int slot) {
    SkBitmap* reusable_scratch =
        job_->scratch_cache &&
                slot < static_cast<int>(job_->scratch_cache->size())
            ? &(*job_->scratch_cache)[static_cast<size_t>(slot)]
            : nullptr;
    std::unique_ptr<StripCanvas> scratch;
    for (;;) {
      int strip = slot;
      if (!job_->one_strip_per_slot) {
        base::AutoLock lock(job_->lock);
#if BUILDFLAG(IS_ASMJS)
        // Run by the thread that consumes the strips, which has to get back
        // to consuming before another one is allowed.
        if (!job_->failed && job_->next >= job_->allowed &&
            job_->next < job_->strips) {
          return;
        }
#else
        while (!job_->failed && job_->next >= job_->allowed &&
               job_->next < job_->strips) {
          job_->available.Wait();
        }
#endif
        if (job_->failed || job_->next >= job_->strips) {
          return;
        }
        strip = job_->next++;
        if (!job_->order.empty()) {
          strip = job_->order[strip];
        }
      }
      const base::TimeTicks strip_started =
          ProfileEnabled() ? base::TimeTicks::Now() : base::TimeTicks();
      auto rastered = RasterStrip(*job_, strip, scratch, reusable_scratch);
      const base::TimeTicks strip_rastered =
          ProfileEnabled() ? base::TimeTicks::Now() : base::TimeTicks();
      // And encoded here, on this thread, while the others raster theirs.
      std::unique_ptr<EncodedBlock> block;
      if (rastered.has_value() && job_->block_encoder) {
        auto encoded = job_->block_encoder->EncodeBlock(
            job_->StripTop(strip), *rastered);
        if (encoded.has_value()) {
          block = std::move(*encoded);
        } else {
          rastered = base::unexpected(encoded.error());
        }
      }
      if (ProfileEnabled()) {
        LOG(INFO) << "shot: profile strip=" << strip << " slot=" << slot
                  << " scratch_kb="
                  << (scratch ? scratch->imageInfo().computeMinByteSize() >> 10
                              : 0)
                  << " start=+"
                  << (strip_started - job_->started).InMillisecondsF()
                  << " raster="
                  << (strip_rastered - strip_started).InMillisecondsF()
                  << " encode="
                  << (base::TimeTicks::Now() - strip_rastered)
                         .InMillisecondsF();
      }
      base::AutoLock lock(job_->lock);
      if (!rastered.has_value()) {
        if (!job_->failed) {
          job_->failed = true;
          job_->error = rastered.error();
        }
      } else {
        job_->done[strip] = 1;
        job_->blocks[strip] = std::move(block);
      }
      job_->completed.Signal();
      if (job_->one_strip_per_slot || job_->failed) {
        return;
      }
    }
  }

 private:
  const raw_ref<SliceJob> job_;
};

}  // namespace

int PaintReadAround(const cc::DisplayItemList& list, bool* reads_back) {
  // A filter can report an unbounded reach -- a colour filter covers the
  // plane -- and this is a number other code does arithmetic on, so it is
  // clamped to something larger than any document blink lays out. Everything
  // that reads it treats "further than the image" and "as far as it goes" the
  // same way.
  constexpr double kMaxReadAround = 1 << 24;
  // A backdrop can sample a shadow whose source lies outside its blur.
  // Count both reaches, including shadows and filters in nested records.
  PaintReach reach;
  ReadAroundExtent(list.paint_op_buffer(), reach);
  if (reach.backdrop > 0) {
    SkNoDrawCanvas canvas(1, 1);
    ExpandBackdropReach(list.paint_op_buffer(), canvas,
                        cc::PlaybackParams(nullptr), reach.backdrop);
  }
  if (reads_back) {
    *reads_back = reach.reads_back;
  }
  const double extent = static_cast<double>(reach.content) + reach.backdrop;
  return static_cast<int>(std::clamp(std::ceil(extent), 0.0, kMaxReadAround));
}

class ImageStream::Impl {
 public:
  Impl(std::unique_ptr<WindowedBitmap> bitmap,
       std::unique_ptr<RowEncoder> encoder,
       const SkSurfaceProps& props,
       SkBitmap* reusable_bitmap,
       std::vector<SkBitmap>* reusable_scratch,
       ThumbnailHistory* thumbnails,
       ImageStreamStats* stats)
      : bitmap_(std::move(bitmap)),
        encoder_(std::move(encoder)),
        props_(props),
        reusable_bitmap_(reusable_bitmap),
        reusable_scratch_(reusable_scratch),
        thumbnails_(thumbnails),
        stats_(stats) {}

  base::expected<void, std::string> AddSlice(
      scoped_refptr<const cc::DisplayItemList> list,
      const gfx::Rect& cull_rect,
      double scale,
      int device_origin,
      int device_top,
      int rows,
      const base::flat_set<cc::PaintImage::Id>& keep_encoded) {
    const SkPixmap whole = bitmap_->pixmap();
    if (device_top != next_row_ || rows <= 0 ||
        device_top + rows > whole.height()) {
      return base::unexpected("slices must tile the image from the top down");
    }
    const base::TimeTicks started = base::TimeTicks::Now();

    SliceJob job;
    job.started = started;
    job.list = std::move(list);
    job.props = props_;
    job.cull_rect = cull_rect;
    job.scale = scale;
    job.device_origin = device_origin;
    job.first_row = device_top;
    job.rows = rows;
    const bool whole_image = device_top == 0 && rows == whole.height();
    // SHOT_SINGLE_STRIP=1 takes this path whatever the size, which is what
    // makes a strip's raster checkable: one canvas over every row is the
    // answer the strips are trying to reproduce, so a page rendered both ways
    // and compared says whether they do. It is a reference, not an option --
    // it holds the whole image at once, which is the thing this class exists
    // not to do. SHOT_STRIP_RASTER_PIXELS moves the line the other way, for
    // measuring a small page in strips: on the demo card, whose shadows
    // reach 100 rows, three strips of 200 rows each rastered 400 and the
    // raster took as long as the whole image did.
    const int raster_limit = EnvInt("SHOT_STRIP_RASTER_PIXELS",
                                    static_cast<int>(kStripRasterPixels));
    bool one_strip =
        whole_image &&
        (static_cast<int64_t>(whole.width()) * rows <= raster_limit ||
         EnvInt("SHOT_SINGLE_STRIP", 0) != 0);
    // The paint's own reach, in the list's coordinates. Two things are
    // measured from it: the rows a strip rasters outside itself, which is a
    // cost and so has a ceiling, and the row an image is needed down to,
    // which is not and does not.
    const int reach =
        one_strip ? 0 : PaintReadAround(*job.list, &job.reads_back);
    // Avoid cutting through a backdrop if the full canvas fits the byte
    // budget of a single strip. This also avoids a stack of intermediate
    // filter surfaces per worker. Encoding still runs in parallel. A zero
    // raster limit explicitly requests strips.
    if (whole_image && job.reads_back && raster_limit > 0 &&
        static_cast<int64_t>(whole.rowBytes()) * rows <= kMaxStripBytes) {
      one_strip = true;
    }
    if (EnvInt("SHOT_BAND_FILLS", 1) == 0) {
      job.reads_back = true;
    }
    if (!one_strip) {
      job.margin = static_cast<int>(std::clamp(
          std::ceil(reach * scale), 0.0,
          static_cast<double>(EnvInt("SHOT_STRIP_MARGIN", kMaxStripMargin))));
    }
    // After the margin, because the margin decides how tall a strip has to be
    // for the rows it rasters twice to stay a fraction of the rows it keeps.
    job.strip_rows =
        one_strip ? rows : StripRowsFor(job.margin, whole.rowBytes(),
                                        job.reads_back);
    job.strips = (rows + job.strip_rows - 1) / job.strip_rows;
    const bool uses_scratch =
        job.margin != 0 ||
        (job.device_origin + job.first_row) % kDitherPeriod != 0;
    const int alignment = encoder_->BlockAlignment(whole_image, job.strip_rows);
    job.block_encoder = alignment ? encoder_.get() : nullptr;
    job.encode_from_scratch =
        job.block_encoder && job.strips > 1 &&
        (uses_scratch || !ImageStream::IsSmall(whole.width(), whole.height()));
    if (job.encode_from_scratch) {
      // The worker can encode its surface before drawing the next strip.
      // Keeping a second copy in the output bitmap would only add a copy
      // and a full image (or committed window) to the live pixel buffers.
      if (bitmap_->pixmap().addr()) {
        bitmap_ = WindowedBitmap::Describe(whole.info());
      }
      if (reusable_bitmap_) {
        reusable_bitmap_->reset();
      }
    } else if (!bitmap_->pixmap().addr()) {
      bitmap_ = WindowedBitmap::Create(whole.info(), reusable_bitmap_);
      if (!bitmap_) {
        return base::unexpected("could not allocate the image's bitmap");
      }
    }
    job.bitmap = bitmap_.get();
    const bool keep_small_buffers =
        bitmap_->retained() ||
        (job.encode_from_scratch && ImageStream::IsSmall(whole.width(),
                                                       whole.height()));
    // Switching geometry or format must not keep yesterday's strip surfaces
    // alive alongside a full bitmap that will never use them.
    if (reusable_scratch_ &&
        (!keep_small_buffers || job.strips == 1 || !uses_scratch)) {
      reusable_scratch_->clear();
    }

    DecodedImages images(stats_, thumbnails_);
    job.images = &images;
    std::vector<int> photo_strips;
    // Which strip last draws each image, from where the images are drawn --
    // so that an image's bytes can go the moment its last strip is encoded.
    // One strip has no "last strip" to speak of: every image is needed until
    // the only strip there is has been encoded, at which point the display
    // list that owns the images is released anyway. So a single-strip image
    // skips the map: walking the paint to index every image, only to answer
    // "strip 0" for each of them, is work a small capture pays for nothing.
    // Small captures also keep their decoded images through the last strip,
    // so there is nothing for the map to time.
    if (job.strips > 1 && !keep_small_buffers) {
      base::flat_map<cc::PaintImage::Id, int> last_strips;
      std::map<cc::PaintImage::Id, std::vector<cc::PaintImage>> encoded_sources;
      scoped_refptr<cc::DiscardableImageMap> map =
          job.list->GenerateDiscardableImageMap(cc::ScrollOffsetMap());
      if (map && !map->empty()) {
        const gfx::Rect slice_css(
            cull_rect.x(),
            cull_rect.y() + static_cast<int>(std::floor(
                                (device_origin + device_top) / scale)),
            cull_rect.width(), static_cast<int>(std::ceil(rows / scale)) + 1);
        for (const cc::DrawImage* draw :
             map->GetDiscardableImagesInRect(slice_css)) {
          const cc::PaintImage::Id id = draw->paint_image().stable_id();
          if (!keep_encoded.contains(id)) {
            encoded_sources[id].push_back(draw->paint_image());
          }
          if (last_strips.contains(id)) {
            continue;
          }
          const auto& rects = map->GetRectsForImage(id);
          // When a photo spans a screenful of strips all the workers can be
          // waiting on a single decode. Pick one strip well inside a photo
          // to do that work early. Limit this to one-use, modest-size images
          // and independently encoded strips with private pixel storage.
          const auto& image = draw->paint_image();
          if (job.encode_from_scratch && rects.size() == 1 &&
              image.IsLazyGenerated() && !image.ShouldAnimate() &&
              static_cast<int64_t>(image.width()) * image.height() <=
                  (2 << 20)) {
            const auto& rect = rects.front();
            const double y =
                (rect.y() - static_cast<double>(cull_rect.y())) * scale -
                device_origin - device_top;
            const double height = rect.height() * scale;
            if (y > 0 && y < rows && height >= 3 * job.strip_rows &&
                rect.width() * scale >= 256) {
              const int strip = static_cast<int>(y) / job.strip_rows + 1;
              if (strip < job.strips) {
                photo_strips.push_back(strip);
              }
            }
          }
          int bottom_css = 0;
          for (const gfx::Rect& rect : rects) {
            bottom_css = std::max(bottom_css, rect.bottom());
          }
          // Past the rows that draw the image, by what an effect drawn from it
          // reaches. cc's map records where an image is, not where the shadow
          // of it lands, and a strip that draws only the shadow still has to
          // decode the image: a 100 px image with a drop shadow 1500 rows
          // below it was released after the strip that drew the image and the
          // shadow came out blank, six strips later.
          //
          // And past that again by the margin, because a strip rasters its
          // margin as well as itself and has to be able to decode everything
          // it rasters -- even the rows it is going to throw away.
          const int bottom_row =
              static_cast<int>(
                  std::ceil((bottom_css + reach - cull_rect.y()) * scale)) +
              job.margin;
          const int last =
              std::clamp((bottom_row - 1 - device_origin - device_top) /
                             job.strip_rows,
                         0,
                         job.strips - 1);
          last_strips[id] = last;
        }
      }
      images.SetLastStrips(std::move(last_strips), job.strips - 1,
                           std::move(encoded_sources));
    } else if (job.strips > 1) {
      images.SetLastStrips({}, job.strips - 1, {});
    }

    auto account = [&](base::TimeDelta encoding,
                       int threads) -> base::expected<void, std::string> {
      const size_t scratch = job.scratch_bytes.load(std::memory_order_relaxed);
      next_row_ += rows;
      stats_->encode += encoding;
      stats_->raster += base::TimeTicks::Now() - started - encoding;
      if (ProfileEnabled()) {
        LOG(INFO)
            << "shot: profile slice rows=" << rows << " reach=" << reach
            << " margin=" << job.margin << " strip_rows=" << job.strip_rows
            << " strips=" << job.strips << " threads=" << threads
            << " direct_blocks=" << job.encode_from_scratch
            << " scratch_kb=" << (scratch >> 10)
            << " window_kb=" << (bitmap_->peak_bytes() >> 10) << " raster="
            << (base::TimeTicks::Now() - started - encoding).InMillisecondsF()
            << " encode=" << encoding.InMillisecondsF();
      }
      stats_->strips += job.strips;
      stats_->threads = std::max(stats_->threads, threads);
      stats_->peak_window_bytes =
          std::max(stats_->peak_window_bytes, bitmap_->peak_bytes() + scratch);
      return base::ok();
    };
    if (job.strips == 1) {
      // One synchronous raster has no producer/consumer queue. Avoid its
      // budget calculation, completion allocation, locks and wakeups as well
      // as the worker thread itself.
      if (!bitmap_->CommitRows(job.StripTop(0), job.StripBottom(0))) {
        return base::unexpected("could not commit memory for the image's rows");
      }
      std::unique_ptr<StripCanvas> scratch;
      auto rastered = RasterStrip(job, 0, scratch, /*reusable_scratch=*/nullptr);
      if (!rastered.has_value()) {
        return base::unexpected(rastered.error());
      }
      const base::TimeTicks encode_started = base::TimeTicks::Now();
      auto appended =
          job.block_encoder
              ? EncodeInBlocks(job.StripTop(0), *rastered, alignment)
              : encoder_->Append(bitmap_->pixmap(), rows);
      const base::TimeDelta encoding = base::TimeTicks::Now() - encode_started;
      if (!appended.has_value()) {
        return base::unexpected(appended.error());
      }
      bitmap_->ReleaseRows(encoder_->consumed_rows());
      images.StripEncoded(0);
      LogMemoryStage("single strip");
      return account(encoding, 1);
    }

    // Threads: as many as there are cores and strips, within what the strips
    // in flight may hold. A strip costs its rows in the bitmap, plus a padded
    // surface per thread when a margin or dither-phase correction needs one.
    const int64_t strip_bytes =
        static_cast<int64_t>(whole.rowBytes()) * job.strip_rows;
    // Keep the scheduling budget conservative for direct block encoding:
    // removing its bitmap must not silently increase raster concurrency.
    const int64_t per_thread =
        strip_bytes +
        (uses_scratch ? static_cast<int64_t>(whole.rowBytes()) *
                            (job.strip_rows + 2 * job.margin +
                             kDitherPeriod - 1)
                      : 0);
    const int64_t strip_budget =
        static_cast<int64_t>(std::max(
            1, EnvInt("SHOT_STRIP_BUDGET_MB",
                      static_cast<int>(kDefaultStripBudgetMb))))
        << 20;
    const int by_budget = static_cast<int>(std::max<int64_t>(
        1, strip_budget / std::max<int64_t>(1, 2 * per_thread)));
    // The strip budget does not include decoded photos. Workers covering
    // the same photo wait on its decode while each keeps a full surface.
#if BUILDFLAG(IS_ASMJS)
    // The host's count says nothing about an instance with one thread.
    const int cores = 1;
#else
    const int cores = base::SysInfo::NumberOfProcessors();
#endif
    const int max_threads =
        EnvInt("SHOT_RASTER_THREADS",
               photo_strips.empty() ? cores : std::min(cores, 12));
    // The budget takes threads away, down to kMinRasterThreads; on a page
    // whose rows are wide enough that one thread's strips exceed it, the
    // floor is what keeps the raster off a single core. An explicit
    // SHOT_RASTER_THREADS still means what it says.
    const int floor = std::min({job.strips, max_threads, kMinRasterThreads});
    const int threads = std::clamp(
        std::max(std::min({job.strips, max_threads, by_budget}), floor), 1,
        16);
    // Strips that may be rastered ahead of the encoder.
    const int lookahead = threads + 2;
    job.one_strip_per_slot = threads == job.strips;
    if (!job.one_strip_per_slot && threads > 1 && !photo_strips.empty()) {
      // Move just one strip to the front of each disjoint interval. No
      // earlier strip is delayed by more than one slot, so the bounded
      // lookahead always contains the next strip needed by the writer.
      const int ahead = std::clamp(EnvInt("SHOT_DECODE_AHEAD", 640), 0, 4096) /
                        job.strip_rows;
      std::ranges::sort(photo_strips);
      int begin = 1;
      for (int strip : photo_strips) {
        const int start = std::max(begin, strip - ahead);
        if (start >= strip) {
          continue;
        }
        if (job.order.empty()) {
          job.order.resize(job.strips);
          std::iota(job.order.begin(), job.order.end(), 0);
        }
        auto first = job.order.begin();
        std::rotate(first + start, first + strip, first + strip + 1);
        begin = strip + 1;
      }
    }

    {
      base::AutoLock lock(job.lock);
      job.done.assign(static_cast<size_t>(job.strips), 0);
      job.blocks.resize(static_cast<size_t>(job.strips));
      job.allowed = std::min(job.strips, lookahead);
      if (!job.encode_from_scratch &&
          !bitmap_->CommitRows(job.StripTop(0),
                               job.StripBottom(job.allowed - 1))) {
        return base::unexpected("could not commit memory for the image's rows");
      }
    }

    // Small captures keep strip surfaces, even without an output bitmap.
    if (keep_small_buffers && uses_scratch && reusable_scratch_) {
      reusable_scratch_->resize(static_cast<size_t>(threads));
      job.scratch_cache = reusable_scratch_.get();
    }
    StripWorker worker(job);
    RasterPool& pool = RasterPool::Get();
    pool.Start(threads, base::BindRepeating(&StripWorker::Run,
                                            base::Unretained(&worker)));
    auto stop_pool = [&](std::string error) {
      {
        base::AutoLock lock(job.lock);
        job.failed = true;
        job.available.Broadcast();
      }
      pool.Wait();
      return base::unexpected(std::move(error));
    };

    base::TimeDelta encoding;
    for (int strip = 0; strip < job.strips; ++strip) {
      std::unique_ptr<EncodedBlock> block;
      {
        base::AutoLock lock(job.lock);
#if BUILDFLAG(IS_ASMJS)
        // No worker is going to raster it; see RasterPool::Start().
        if (!job.failed && !job.done[strip]) {
          base::AutoUnlock unlock(job.lock);
          worker.Run(0);
        }
        CHECK(job.failed || job.done[strip]);
#else
        while (!job.failed && !job.done[strip]) {
          job.completed.Wait();
        }
#endif
        if (job.failed) {
          std::string error = job.error;
          base::AutoUnlock unlock(job.lock);
          return stop_pool(std::move(error));
        }
        block = std::move(job.blocks[strip]);
      }
      const base::TimeTicks encode_started = base::TimeTicks::Now();
      // Encoded on the worker already, or encoded here now: the time counted
      // as "encode" is what the owning thread waited on the encoder for,
      // either way.
      auto appended =
          block ? encoder_->AppendBlock(std::move(block))
                : encoder_->Append(bitmap_->pixmap(), job.StripBottom(strip) -
                                                          job.StripTop(strip));
      encoding += base::TimeTicks::Now() - encode_started;
      if (!appended.has_value()) {
        return stop_pool(appended.error());
      }
      bitmap_->ReleaseRows(encoder_->consumed_rows());
      images.StripEncoded(strip);
      if (strip % 20 == 0) {
        LogMemoryStage(("strip " + base::NumberToString(
                                       job.first_row / job.strip_rows + strip))
                           .c_str());
      }
      base::AutoLock lock(job.lock);
      if (job.allowed < job.strips) {
        if (!job.encode_from_scratch &&
            !bitmap_->CommitRows(job.StripTop(job.allowed),
                                 job.StripBottom(job.allowed))) {
          base::AutoUnlock unlock(job.lock);
          return stop_pool("could not commit memory for the image's rows");
        }
        ++job.allowed;
        if (job.allowed == job.strips) {
          // All remaining workers must wake to observe the end of the job.
          job.available.Broadcast();
        } else {
          job.available.Signal();
        }
      }
    }
    pool.Wait();

    return account(encoding, threads);
  }

  // Rows [first_row, first_row + rows), rastered on this thread as one
  // strip, encoded as several blocks at once: the thread pool's workers
  // take all but the first, this thread takes that one, and the blocks are
  // appended in order as they finish. A small capture is the one whose
  // encode was not overlapped with anything, and the one that most often is
  // the whole capture.
  base::expected<void, std::string> EncodeInBlocks(int first_row,
                                                   const SkPixmap& pixels,
                                                   int alignment) {
    // Blocks of at least kMinBlockRows: below that the deflate window's
    // warm-up and a task's posting cost more than a thread saves. One block
    // is the plain path.
    constexpr int kMinBlockRows = 48;
    const int rows = pixels.height();
    int workers = std::clamp(rows / kMinBlockRows, 1, kMaxEncodeBlocks);
    // Chroma rows have to stay together. JPEG restart intervals must also
    // have equal lengths, except for the last one.
    int block_rows = 0;
    if (alignment > 1) {
      const int group = workers * alignment;
      block_rows = (rows + group - 1) / group * alignment;
      workers = (rows + block_rows - 1) / block_rows;
    }
    if (workers == 1) {
      auto encoded = encoder_->EncodeBlock(first_row, pixels);
      if (!encoded.has_value()) {
        return base::unexpected(encoded.error());
      }
      return encoder_->AppendBlock(std::move(*encoded));
    }
    struct Shared {
      base::Lock lock;
      base::ConditionVariable done{&lock};
      std::vector<std::unique_ptr<EncodedBlock>> blocks GUARDED_BY(lock);
      std::vector<uint8_t> finished GUARDED_BY(lock);
      std::string error GUARDED_BY(lock);
    };
    Shared shared;
    {
      base::AutoLock lock(shared.lock);
      shared.blocks.resize(static_cast<size_t>(workers));
      shared.finished.assign(static_cast<size_t>(workers), 0);
    }
    auto encode = [](RowEncoder* encoder, Shared* shared,
                     const SkPixmap& pixels, int first_row, int workers,
                     int block_rows, int index) {
      auto boundary = [&](int i) {
        if (i == workers) {
          return pixels.height();
        }
        return block_rows ? i * block_rows : pixels.height() * i / workers;
      };
      const int top = boundary(index);
      const int bottom = boundary(index + 1);
      SkPixmap block_pixels;
      CHECK(pixels.extractSubset(
          &block_pixels, SkIRect::MakeXYWH(0, top, pixels.width(), bottom - top)));
      auto encoded = encoder->EncodeBlock(first_row + top, block_pixels);
      base::AutoLock lock(shared->lock);
      if (encoded.has_value()) {
        shared->blocks[static_cast<size_t>(index)] = std::move(*encoded);
      } else if (shared->error.empty()) {
        shared->error = encoded.error();
      }
      shared->finished[static_cast<size_t>(index)] = 1;
      shared->done.Broadcast();
    };
    // USER_BLOCKING: the capture is waiting on these. Unretained is sound
    // because this frame outlives every task it posted: it waits for each
    // block below before returning, on every path.
    for (int index = 1; index < workers; ++index) {
      if (!base::ThreadPool::PostTask(
          FROM_HERE, {base::TaskPriority::USER_BLOCKING,
                      base::TaskShutdownBehavior::BLOCK_SHUTDOWN},
          base::BindOnce(encode, base::Unretained(encoder_.get()),
                         base::Unretained(&shared), pixels, first_row, workers,
                         block_rows, index))) {
        // A rejected task cannot signal shared.done.
        encode(encoder_.get(), &shared, pixels, first_row, workers, block_rows,
               index);
      }
    }
    encode(encoder_.get(), &shared, pixels, first_row, workers, block_rows, 0);
    for (int index = 0; index < workers; ++index) {
      std::unique_ptr<EncodedBlock> block;
      {
        base::AutoLock lock(shared.lock);
        while (!shared.finished[static_cast<size_t>(index)]) {
          shared.done.Wait();
        }
        block = std::move(shared.blocks[static_cast<size_t>(index)]);
      }
      if (!block) {
        // Every task must still finish before `shared` goes away.
        base::AutoLock lock(shared.lock);
        for (int rest = index + 1; rest < workers; ++rest) {
          while (!shared.finished[static_cast<size_t>(rest)]) {
            shared.done.Wait();
          }
        }
        return base::unexpected(shared.error);
      }
      if (auto appended = encoder_->AppendBlock(std::move(block));
          !appended.has_value()) {
        base::AutoLock lock(shared.lock);
        for (int rest = index + 1; rest < workers; ++rest) {
          while (!shared.finished[static_cast<size_t>(rest)]) {
            shared.done.Wait();
          }
        }
        return appended;
      }
    }
    return base::ok();
  }

  // The thread pool's foreground workers plus this thread; see
  // kMaxUnblockedTasks in shot_runtime.cc.
#if BUILDFLAG(IS_ASMJS)
  // No pool to hand a block to; EncodeInBlocks() waits for the ones it posts.
  static constexpr int kMaxEncodeBlocks = 1;
#else
  static constexpr int kMaxEncodeBlocks = 4;
#endif

  base::expected<Bytes, std::string> Finish() {
    if (next_row_ != bitmap_->pixmap().height()) {
      return base::unexpected("the image's rows were not all rastered");
    }
    const base::TimeTicks started = base::TimeTicks::Now();
    auto out = encoder_->Finish();
    stats_->encode += base::TimeTicks::Now() - started;
    stats_->encoded_bytes = encoder_->written();
    return out;
  }

 private:
  std::unique_ptr<WindowedBitmap> bitmap_;
  std::unique_ptr<RowEncoder> encoder_;
  const SkSurfaceProps props_;
  const raw_ptr<SkBitmap> reusable_bitmap_;
  // The caller's kept strip surfaces, used only for small captures.
  const raw_ptr<std::vector<SkBitmap>> reusable_scratch_;
  const raw_ptr<ThumbnailHistory> thumbnails_;
  const raw_ptr<ImageStreamStats> stats_;
  int next_row_ = 0;
};

// static
bool ImageStream::IsSmall(int width, int height) {
  return static_cast<int64_t>(width) * height <= kSmallCapturePixels;
}

// static
base::expected<std::unique_ptr<ImageStream>, std::string> ImageStream::Create(
    int width,
    int height,
    const ScreenshotRequest& request,
    bool opaque,
    const SkSurfaceProps& props,
    base::File output,
    ImageBuffers& buffers,
    bool retain_encoded) {
  const SkImageInfo info = SkImageInfo::MakeN32Premul(width, height);
  const int quality = request.quality.value_or(kDefaultLossyQuality);
  static const bool allow_thumbnails = EnvInt("SHOT_THUMBNAILS", 1) != 0;
  if (retain_encoded && allow_thumbnails && IsSmall(width, height)) {
    if (!buffers.thumbnails) {
      buffers.thumbnails = std::make_unique<ThumbnailHistory>();
    }
  } else {
    buffers.thumbnails.reset();
  }
  static const bool allow_png = EnvInt("SHOT_PNG_HISTORY", 1) != 0;
  static const bool allow_jpeg = EnvInt("SHOT_JPEG_HISTORY", 1) != 0;
  if (retain_encoded && IsSmall(width, height) &&
      ((allow_png && request.type == "png") ||
       (allow_jpeg && request.type == "jpeg"))) {
    const std::optional<int> jpeg_quality =
        request.type == "jpeg" ? std::optional(quality) : std::nullopt;
    if (!buffers.blocks || buffers.blocks->width != width ||
        buffers.blocks->opaque != opaque ||
        buffers.blocks->jpeg_quality != jpeg_quality) {
      buffers.blocks = std::make_unique<ImageBuffers::BlockHistory>();
      buffers.blocks->width = width;
      buffers.blocks->opaque = opaque;
      buffers.blocks->jpeg_quality = jpeg_quality;
    }
  } else {
    buffers.blocks.reset();
  }
  static const bool allow_webp = EnvInt("SHOT_WEBP_HISTORY", 1) != 0;
  if (retain_encoded && allow_webp && request.type == "webp" &&
      IsSmall(width, height)) {
    if (!buffers.webp) {
      buffers.webp = std::make_unique<WebpHistory>();
    }
  } else {
    buffers.webp.reset();
  }
  const bool uses_blocks = request.type == "png" || request.type == "jpeg" ||
                           (request.type == "webp" && quality < 100);
  std::unique_ptr<WindowedBitmap> bitmap =
      uses_blocks ? WindowedBitmap::Describe(info)
                  : WindowedBitmap::Create(info, &buffers.bitmap);
  if (!bitmap) {
    return base::unexpected("could not reserve a " +
                            base::NumberToString(width) + "x" +
                            base::NumberToString(height) + " bitmap");
  }
  auto encoder = MakeRowEncoder(*bitmap, request, opaque, quality,
                                std::move(output), buffers);
  if (!encoder.has_value()) {
    return base::unexpected(encoder.error());
  }
  auto stream = base::WrapUnique(new ImageStream(nullptr));
  stream->impl_ = std::make_unique<Impl>(
      std::move(bitmap), std::move(*encoder), props, &buffers.bitmap,
      &buffers.scratch, buffers.thumbnails.get(), &stream->stats_);
  return stream;
}

ImageStream::ImageStream(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

ImageStream::~ImageStream() = default;

base::expected<void, std::string> ImageStream::AddSlice(
    scoped_refptr<const cc::DisplayItemList> list,
    const gfx::Rect& cull_rect,
    double scale,
    int device_origin,
    int device_top,
    int rows,
    const base::flat_set<cc::PaintImage::Id>& keep_encoded) {
  return impl_->AddSlice(std::move(list), cull_rect, scale, device_origin,
                         device_top, rows, keep_encoded);
}

base::expected<Bytes, std::string> ImageStream::Finish() {
  return impl_->Finish();
}

}  // namespace shot

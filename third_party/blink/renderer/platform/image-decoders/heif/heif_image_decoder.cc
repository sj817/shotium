// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "third_party/blink/renderer/platform/image-decoders/heif/heif_image_decoder.h"

#include <libheif/heif.h>
#include <libheif/heif_sequences.h>

#include <algorithm>
#include <array>
#include <utility>

#include "base/containers/heap_array.h"
#include "base/containers/span.h"
#include "base/numerics/byte_conversions.h"
#include "base/numerics/checked_math.h"
#include "skia/ext/color_profile.h"
#include "third_party/blink/renderer/platform/image-decoders/fast_shared_buffer_reader.h"
#include "third_party/blink/renderer/platform/wtf/text/atomic_string.h"
#include "third_party/skia/include/core/SkData.h"
#include "third_party/skia/include/core/SkPixmap.h"

namespace blink {

namespace {

constexpr size_t kMaxFileTypeBoxBytes = 4096;
constexpr size_t kMaxEncodedBytes = 64 * 1024 * 1024;
constexpr size_t kMaxPixels = 64 * 1024 * 1024;
constexpr size_t kMaxCodecMemory = 512 * 1024 * 1024;
constexpr uint32_t kMaxColorProfileBytes = 4 * 1024 * 1024;
constexpr size_t kRgbaBytesPerPixel = 4;

}  // namespace

struct HeifImageDecoder::Source {
  // libheif borrows the encoded bytes until the image handle and context die.
  sk_sp<const SkData> bytes;
  std::unique_ptr<heif_context, decltype(&heif_context_free)> context{
      heif_context_alloc(), heif_context_free};
  std::unique_ptr<heif_image_handle, decltype(&heif_image_handle_release)> handle{
      nullptr, heif_image_handle_release};
  std::unique_ptr<heif_track, decltype(&heif_track_release)> track{
      nullptr, heif_track_release};
};

// static
HeifImageDecoder::FileType HeifImageDecoder::SniffFileType(
    const FastSharedBufferReader& reader,
    size_t data_size) {
  if (data_size < 8) {
    return FileType::kNoMatch;
  }

  std::array<uint8_t, 16> header_buffer;
  auto header = reader.GetConsecutiveData(0, 8, header_buffer);
  if (header.subspan<4, 4>() != base::byte_span_from_cstring("ftyp")) {
    return FileType::kNoMatch;
  }

  uint64_t box_size = base::U32FromBigEndian(header.first<4>());
  size_t header_size = 8;
  if (box_size == 1) {
    header_size = 16;
    if (data_size < header_size) {
      return FileType::kIncomplete;
    }
    header = reader.GetConsecutiveData(0, header_size, header_buffer);
    box_size = base::U64FromBigEndian(header.subspan<8, 8>());
  }
  if (box_size < header_size + 8 || box_size > kMaxFileTypeBoxBytes ||
      box_size % 4 != 0) {
    return FileType::kNoMatch;
  }
  if (box_size > data_size) {
    return FileType::kIncomplete;
  }

  std::array<uint8_t, kMaxFileTypeBoxBytes> box_buffer;
  const auto box =
      reader.GetConsecutiveData(0, static_cast<size_t>(box_size), box_buffer);
  bool has_mif1 = false;
  bool has_hevc_sequence = false;
  bool has_avif = false;
  for (size_t offset = header_size; offset < box.size(); offset += 4) {
    if (offset == header_size + 4) {
      continue;  // The minor version follows the major brand.
    }
    const auto brand = box.subspan(offset, 4u);
    if (brand == base::byte_span_from_cstring("heic") ||
        brand == base::byte_span_from_cstring("heix") ||
        brand == base::byte_span_from_cstring("heim") ||
        brand == base::byte_span_from_cstring("heis")) {
      return FileType::kHeic;
    }
    has_hevc_sequence |= brand == base::byte_span_from_cstring("hevc") ||
                         brand == base::byte_span_from_cstring("hevx");
    has_mif1 |= brand == base::byte_span_from_cstring("mif1");
    has_avif |= brand == base::byte_span_from_cstring("avif") ||
                brand == base::byte_span_from_cstring("avis");
  }
  if (has_avif) {
    return FileType::kNoMatch;
  }
  if (has_hevc_sequence) {
    return FileType::kHeic;
  }
  return has_mif1 ? FileType::kHeif : FileType::kNoMatch;
}

HeifImageDecoder::HeifImageDecoder(bool is_heic,
                                   AlphaOption alpha_option,
                                   ColorBehavior color_behavior,
                                   wtf_size_t max_decoded_bytes)
    : ImageDecoder(alpha_option,
                   kDefaultBitDepth,
                   color_behavior,
                   cc::AuxImage::kDefault,
                   max_decoded_bytes),
      is_heic_(is_heic) {}

HeifImageDecoder::~HeifImageDecoder() = default;

String HeifImageDecoder::FilenameExtension() const {
  return is_heic_ ? "heic" : "heif";
}

const AtomicString& HeifImageDecoder::MimeType() const {
  DEFINE_STATIC_LOCAL(const AtomicString, heic, ("image/heic"));
  DEFINE_STATIC_LOCAL(const AtomicString, heif, ("image/heif"));
  return is_heic_ ? heic : heif;
}

void HeifImageDecoder::DecodeSize() {
  if (!IsAllDataReceived() || !data_) {
    return;
  }
  if (data_->size() > kMaxEncodedBytes) {
    SetFailed();
    return;
  }

  // Match Blink's process lifetime. The SDK has a built-in HEVC decoder and
  // is built with external plugin loading disabled.
  static const bool initialized = heif_init(nullptr).code == heif_error_Ok;
  if (!initialized) {
    SetFailed();
    return;
  }

  auto source = std::make_unique<Source>();
  if (!source->context) {
    SetFailed();
    return;
  }
  heif_context_set_max_decoding_threads(source->context.get(), 0);
  auto* limits = heif_context_get_security_limits(source->context.get());
  limits->max_image_size_pixels = kMaxPixels;
  limits->max_number_of_tiles = 1024;
  limits->max_color_profile_size = kMaxColorProfileBytes;
  limits->max_total_memory = kMaxCodecMemory;

  source->bytes = data_->GetAsSkData();
  if (!source->bytes ||
      heif_context_read_from_memory_without_copy(
          source->context.get(), source->bytes->data(), source->bytes->size(),
          nullptr)
              .code != heif_error_Ok) {
    SetFailed();
    return;
  }
  heif_image_handle* handle = nullptr;
  const heif_error primary =
      heif_context_get_primary_image_handle(source->context.get(), &handle);
  int width;
  int height;
  if (primary.code == heif_error_Ok) {
    source->handle.reset(handle);
    width = heif_image_handle_get_width(handle);
    height = heif_image_handle_get_height(handle);
  } else {
    if (primary.subcode != heif_suberror_No_or_invalid_primary_item) {
      SetFailed();
      return;
    }
    // A sequence-only HEIF stores its pictures in a track. Use the first
    // frame of the picture track for a static capture.
    source->track.reset(heif_context_get_track(source->context.get(), 0));
    uint16_t track_width = 0;
    uint16_t track_height = 0;
    if (!source->track ||
        heif_track_get_track_handler_type(source->track.get()) !=
            heif_track_type_image_sequence ||
        heif_track_get_image_resolution(source->track.get(), &track_width,
                                        &track_height)
                .code != heif_error_Ok) {
      SetFailed();
      return;
    }
    width = track_width;
    height = track_height;
  }
  if (width <= 0 || height <= 0 ||
      uint64_t{static_cast<unsigned>(width)} * static_cast<unsigned>(height) >
          std::min(kMaxPixels, GetMaxDecodedBytes() / kRgbaBytesPerPixel)) {
    SetFailed();
    return;
  }
  if (!SetSize(width, height)) {
    return;
  }

  if (handle && !IgnoresColorSpace()) {
    const size_t profile_size =
        heif_image_handle_get_raw_color_profile_size(handle);
    if (profile_size && profile_size <= kMaxColorProfileBytes) {
      auto icc = base::HeapArray<uint8_t>::Uninit(profile_size);
      if (heif_image_handle_get_raw_color_profile(handle, icc.data()).code ==
          heif_error_Ok) {
        auto profile = skia::ColorProfile::Make(icc.as_span());
        if (profile && profile->IsRGB()) {
          SetEmbeddedColorProfile(std::move(profile));
        }
      }
    }
  }
  source_ = std::move(source);
}

wtf_size_t HeifImageDecoder::DecodeFrameCount() {
  return IsSizeAvailable() ? 1 : frame_buffer_cache_.size();
}

void HeifImageDecoder::Decode(wtf_size_t index) {
  ImageFrame& frame = frame_buffer_cache_[index];
  if (frame.GetStatus() == ImageFrame::kFrameComplete || !source_ || Failed()) {
    return;
  }

  std::unique_ptr<heif_decoding_options, decltype(&heif_decoding_options_free)>
      options(heif_decoding_options_alloc(), heif_decoding_options_free);
  if (!options) {
    SetFailed();
    return;
  }
  options->convert_hdr_to_8bit = true;
  options->strict_decoding = true;
  options->num_codec_threads = 1;
  // An ICC-tagged image must reach Blink in its original RGB color space.
  options->output_image_nclx_profile_passthrough = HasEmbeddedColorProfile();

  heif_image* decoded = nullptr;
  options->ignore_sequence_editlist = true;
  const heif_error result =
      source_->track ? heif_track_decode_next_image(
                           source_->track.get(), &decoded, heif_colorspace_RGB,
                           heif_chroma_interleaved_RGBA, options.get())
                     : heif_decode_image(source_->handle.get(), &decoded,
                                         heif_colorspace_RGB,
                                         heif_chroma_interleaved_RGBA,
                                         options.get());
  std::unique_ptr<heif_image, decltype(&heif_image_release)> image(
      decoded, heif_image_release);
  if (result.code != heif_error_Ok || !image) {
    SetFailed();
    return;
  }

  constexpr auto channel = heif_channel_interleaved;
  const int width = heif_image_get_width(image.get(), channel);
  const int height = heif_image_get_height(image.get(), channel);
  size_t stride = 0;
  const auto* pixels =
      heif_image_get_plane_readonly2(image.get(), channel, &stride);
  size_t plane_bytes = 0;
  if (!pixels || width != Size().width() || height != Size().height() ||
      heif_image_get_bits_per_pixel(image.get(), channel) != 32 ||
      stride < static_cast<size_t>(width) * kRgbaBytesPerPixel ||
      !base::CheckMul(stride, height).AssignIfValid(&plane_bytes) ||
      plane_bytes > kMaxCodecMemory) {
    SetFailed();
    return;
  }

  const bool has_alpha =
      source_->track ? heif_track_has_alpha_channel(source_->track.get())
                     : heif_image_handle_has_alpha_channel(source_->handle.get());
  SkAlphaType alpha = kOpaque_SkAlphaType;
  if (has_alpha) {
    alpha = heif_image_is_premultiplied_alpha(image.get())
                ? kPremul_SkAlphaType
                : kUnpremul_SkAlphaType;
  }
  const SkPixmap source_pixels(
      SkImageInfo::Make(width, height, kRGBA_8888_SkColorType, alpha,
                        ColorSpaceForSkImages()),
      pixels, stride);
  if (!frame.AllocatePixelData(width, height, ColorSpaceForSkImages()) ||
      !source_pixels.readPixels(frame.Bitmap().pixmap())) {
    frame.ClearPixelData();
    SetFailed();
    return;
  }

  DoDecodeTimeColorTransformIfNeeded(frame, SkIRect::MakeWH(width, height));
  frame.SetOriginalFrameRect(gfx::Rect(Size()));
  frame.SetHasAlpha(has_alpha);
  frame.SetPixelsChanged(true);
  frame.SetStatus(ImageFrame::kFrameComplete);
}

}  // namespace blink

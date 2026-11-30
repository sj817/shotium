// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef THIRD_PARTY_BLINK_RENDERER_PLATFORM_IMAGE_DECODERS_HEIF_HEIF_IMAGE_DECODER_H_
#define THIRD_PARTY_BLINK_RENDERER_PLATFORM_IMAGE_DECODERS_HEIF_HEIF_IMAGE_DECODER_H_

#include <memory>

#include "third_party/blink/renderer/platform/image-decoders/image_decoder.h"

namespace blink {

class FastSharedBufferReader;

class HeifImageDecoder final : public ImageDecoder {
 public:
  enum class FileType { kNoMatch, kIncomplete, kHeic, kHeif };

  static FileType SniffFileType(const FastSharedBufferReader&, size_t);

  HeifImageDecoder(bool is_heic, AlphaOption, ColorBehavior, wtf_size_t);
  ~HeifImageDecoder() override;

  String FilenameExtension() const override;
  const AtomicString& MimeType() const override;

 private:
  struct Source;

  void DecodeSize() override;
  wtf_size_t DecodeFrameCount() override;
  void Decode(wtf_size_t) override;

  const bool is_heic_;
  std::unique_ptr<Source> source_;
};

}  // namespace blink

#endif  // THIRD_PARTY_BLINK_RENDERER_PLATFORM_IMAGE_DECODERS_HEIF_HEIF_IMAGE_DECODER_H_

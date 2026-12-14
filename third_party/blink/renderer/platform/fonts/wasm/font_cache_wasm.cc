// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// FontCache's platform half for a WebAssembly instance.
//
// There is no system font service to consult. Every font there is one the
// embedder gave skia::DefaultFontMgr(), so a fallback is a question for that
// manager and nothing else: which of its faces has this character.

#include "third_party/blink/renderer/platform/fonts/font_cache.h"

#include "skia/ext/font_utils.h"
#include "third_party/blink/renderer/platform/fonts/font_description.h"
#include "third_party/blink/renderer/platform/fonts/font_face_creation_params.h"
#include "third_party/blink/renderer/platform/fonts/font_platform_data.h"
#include "third_party/blink/renderer/platform/fonts/simple_font_data.h"
#include "third_party/blink/renderer/platform/wtf/std_lib_extras.h"
#include "third_party/blink/renderer/platform/wtf/text/atomic_string.h"
#include "third_party/skia/include/core/SkFontMgr.h"
#include "third_party/skia/include/core/SkString.h"
#include "third_party/skia/include/core/SkTypeface.h"

namespace blink {

namespace {

AtomicString& MutableSystemFontFamily() {
  DEFINE_THREAD_SAFE_STATIC_LOCAL(AtomicString, system_font_family, ());
  return system_font_family;
}

}  // namespace

// static
const AtomicString& FontCache::SystemFontFamily() {
  return MutableSystemFontFamily();
}

// static
void FontCache::SetSystemFontFamily(const AtomicString& family_name) {
  MutableSystemFontFamily() = family_name;
}

const SimpleFontData* FontCache::PlatformFallbackFontForCharacter(
    const FontDescription& font_description,
    UChar32 character,
    const SimpleFontData*,
    FontFallbackPriority) {
  sk_sp<SkTypeface> typeface =
      skia::DefaultFontMgr()->matchFamilyStyleCharacter(
          nullptr, font_description.SkiaFontStyle(), nullptr, 0, character);
  if (!typeface) {
    return nullptr;
  }
  // By family, so that the face goes through the same creation and caching as
  // one a document named.
  SkString family;
  typeface->getFamilyName(&family);
  const FontFaceCreationParams creation_params(
      AtomicString::FromUtf8(family.c_str()));
  const FontPlatformData* platform_data =
      GetFontPlatformData(font_description, creation_params);
  return platform_data ? FontDataFromFontPlatformData(platform_data) : nullptr;
}

}  // namespace blink

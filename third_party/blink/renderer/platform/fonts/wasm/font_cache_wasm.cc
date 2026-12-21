// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// FontCache's platform half for a WebAssembly instance.
//
// There is no system font service to consult. Every font there is one the
// embedder gave skia::DefaultFontMgr(), so a fallback is a question for that
// manager: which of its faces has this character.
//
// It is asked Windows' questions first, as Linux is (script_table_fallback.cc),
// so that a host holding the same fonts gets the same fallback fonts, and so
// the same pixels; then -- where Windows asks DirectWrite and Linux asks
// fontconfig -- the first font the host added that has the character.

#include "third_party/blink/renderer/platform/fonts/font_cache.h"

#include <string>
#include <utility>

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
    FontFallbackPriority fallback_priority) {
  if (const SimpleFontData* font_data = FallbackAsWindowsDoes(
          font_description, character, fallback_priority)) {
    return font_data;
  }
  // Where Windows asks DirectWrite: the first font the host added that has
  // the character.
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
  const FontPlatformData* data = GetFontPlatformData(
      font_description,
      FontFaceCreationParams(AtomicString::FromUtf8(family.c_str())));
  if (data && data->FontContainsCharacter(character)) {
    return FontDataFromFontPlatformData(data);
  }
  // A web font the host declared has no family here, and its files may each
  // cover part of one: it is this typeface or nothing.
  if (!typeface->unicharToGlyph(character)) {
    return nullptr;
  }
  const bool synthetic_bold =
      font_description.Weight() >=
          FontSelectionValue(typeface->fontStyle().weight() + 200) &&
      font_description.SyntheticBoldAllowed();
  const bool synthetic_italic =
      font_description.Style() > kNormalSlopeValue && !typeface->isItalic() &&
      font_description.SyntheticItalicAllowed();
  return FontDataFromFontPlatformData(MakeGarbageCollected<FontPlatformData>(
      std::move(typeface), std::string(family.c_str(), family.size()),
      font_description.EffectiveFontSize(), synthetic_bold, synthetic_italic,
      font_description.TextRendering(), ResolvedFontFeatures(),
      font_description.Orientation()));
}

}  // namespace blink

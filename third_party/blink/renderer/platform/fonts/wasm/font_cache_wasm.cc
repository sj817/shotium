// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// FontCache's platform half for a WebAssembly instance: Linux's
// (linux/font_cache_linux.cc), asking the fonts the host added where that asks
// fontconfig. shot/shot_wasm_fonts.cc orders them as fontconfig would.

#include "third_party/blink/renderer/platform/fonts/font_cache.h"

#include <string>
#include <utility>

#include "skia/ext/font_utils.h"
#include "third_party/blink/renderer/platform/fonts/bitmap_glyphs_block_list.h"
#include "third_party/blink/renderer/platform/fonts/font_description.h"
#include "third_party/blink/renderer/platform/fonts/font_fallback_priority.h"
#include "third_party/blink/renderer/platform/fonts/font_platform_data.h"
#include "third_party/blink/renderer/platform/fonts/simple_font_data.h"
#include "third_party/blink/renderer/platform/wtf/std_lib_extras.h"
#include "third_party/blink/renderer/platform/wtf/text/atomic_string.h"
#include "third_party/blink/renderer/platform/wtf/text/character_names.h"
#include "third_party/skia/include/core/SkFontMgr.h"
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
  const bool emoji = IsEmojiPresentationEmoji(fallback_priority);
  if (emoji) {
    character = uchar::kFamily;
  }
  // First try the specified font with standard style & weight.
  if (!emoji && (font_description.Style() == kItalicSlopeValue ||
                 font_description.Weight() >= kBoldThreshold)) {
    if (const SimpleFontData* font_data =
            FallbackOnStandardFontStyle(font_description, character)) {
      return font_data;
    }
  }

  const std::string locale =
      emoji ? kColorEmojiLocale : font_description.LocaleOrDefault().Ascii();
  const char* locales[] = {locale.c_str()};
  sk_sp<SkTypeface> typeface =
      skia::DefaultFontMgr()->matchFamilyStyleCharacter(
          nullptr, font_description.SkiaFontStyle(), locales, 1, character);
  if (!typeface) {
    return nullptr;
  }
  const bool synthetic_bold =
      typeface->fontStyle().weight() < SkFontStyle::kBold_Weight &&
      font_description.Weight() >= kBoldThreshold &&
      font_description.SyntheticBoldAllowed();
  const bool synthetic_italic =
      !typeface->isItalic() && font_description.Style() == kItalicSlopeValue &&
      font_description.SyntheticItalicAllowed();
  const bool avoid_bitmaps =
      BitmapGlyphsBlockList::ShouldAvoidEmbeddedBitmapsForTypeface(*typeface);
  // No family: Linux opens a fallback font by its file, and one without a name
  // is drawn with the default style (FontPlatformData::QuerySystemRenderStyle).
  FontPlatformData* data = MakeGarbageCollected<FontPlatformData>(
      std::move(typeface), std::string(), font_description.EffectiveFontSize(),
      synthetic_bold, synthetic_italic, font_description.TextRendering(),
      font_description.ResolveFontFeatures(), font_description.Orientation());
  data->SetAvoidEmbeddedBitmaps(avoid_bitmaps);
  return FontDataFromFontPlatformData(data);
}

}  // namespace blink

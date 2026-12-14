// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// FontCache::FallbackAsWindowsDoes(), for Linux and WebAssembly.
//
// shot draws and measures text the same way on every platform, so with the
// same fonts a page renders the same pixels everywhere -- except where a
// character none of the page's fonts has is concerned, which each platform
// answers by asking its own system: DirectWrite, fontconfig, or in
// WebAssembly the host's fonts in order. Asking Windows' questions first, in
// Windows' order, makes them agree wherever the fonts Windows would choose are
// there: win/font_cache_skia_win.cc does exactly this before DirectWrite.

#include "third_party/blink/renderer/platform/fonts/font_cache.h"

#include "base/containers/span.h"
#include "skia/ext/font_utils.h"
#include "third_party/blink/renderer/platform/fonts/font_description.h"
#include "third_party/blink/renderer/platform/fonts/font_face_creation_params.h"
#include "third_party/blink/renderer/platform/fonts/font_fallback_priority.h"
#include "third_party/blink/renderer/platform/fonts/font_platform_data.h"
#include "third_party/blink/renderer/platform/fonts/simple_font_data.h"
#include "third_party/blink/renderer/platform/fonts/win/font_fallback_win.h"
#include "third_party/blink/renderer/platform/text/character.h"
#include "third_party/blink/renderer/platform/wtf/text/atomic_string.h"

namespace blink {

const SimpleFontData* FontCache::FallbackAsWindowsDoes(
    const FontDescription& font_description,
    UChar32 character,
    FontFallbackPriority fallback_priority) {
  // win/font_cache_skia_win.cc's PlatformFallbackFontForCharacter(), up to
  // where it asks DirectWrite.
  if (!IsEmojiPresentationEmoji(fallback_priority) &&
      (font_description.Style() == kItalicSlopeValue ||
       font_description.Weight() >= kBoldWeightValue)) {
    if (const SimpleFontData* font_data =
            FallbackOnStandardFontStyle(font_description, character)) {
      return font_data;
    }
  }
  if (fallback_priority == FontFallbackPriority::kText &&
      Character::IsEmoji(character)) {
    fallback_priority = FontFallbackPriority::kEmojiText;
  }

  const auto by_family =
      [&](const AtomicString& family) -> const SimpleFontData* {
    const FontPlatformData* data =
        GetFontPlatformData(font_description, FontFaceCreationParams(family));
    // The family itself, as DirectWrite would answer, not a metric-compatible
    // stand-in fontconfig offers for it on Linux.
    return data && data->Typeface() &&
                   TypefaceHasFamilyName(*data->Typeface(),
                                         family.Utf8().c_str()) &&
                   data->FontContainsCharacter(character)
               ? FontDataFromFontPlatformData(data)
               : nullptr;
  };

  // GetFallbackFamilyNameFromHardcodedChoices(): the script's family, then
  // the same wide-coverage lists in the same order.
  UScriptCode script = USCRIPT_COMMON;
  if (const AtomicString& family = GetFallbackFamily(
          character, font_description.GenericFamily(),
          font_description.Locale(), fallback_priority,
          *skia::DefaultFontMgr(), script);
      !family.empty()) {
    if (const SimpleFontData* font_data = by_family(family)) {
      return font_data;
    }
  }
  static const char* const kCjkFonts[] = {
      "arial unicode ms", "ms pgothic", "simsun", "gulim", "pmingliu",
      "wenquanyi zen hei", "ar pl shanheisun uni", "ar pl zenkai uni",
      "han nom a", "code2000"};
  static const char* const kCommonFonts[] = {
      "tahoma", "arial unicode ms", "lucida sans unicode",
      "microsoft sans serif", "palatino linotype", "dejavu serif",
      "dejavu sasns", "freeserif", "freesans", "gentium", "gentiumalt",
      "ms pgothic", "simsun", "gulim", "pmingliu", "code2000"};
  const base::span<const char* const> pan_unicode =
      script == USCRIPT_HAN ? base::span<const char* const>(kCjkFonts)
                            : base::span<const char* const>(kCommonFonts);
  for (const char* name : pan_unicode) {
    if (const SimpleFontData* font_data = by_family(AtomicString(name))) {
      return font_data;
    }
  }
  return nullptr;
}

}  // namespace blink

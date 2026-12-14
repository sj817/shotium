// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// FontCache's platform half for a WebAssembly instance.
//
// There is no system font service to consult. Every font there is one the
// embedder gave skia::DefaultFontMgr(), so a fallback is a question for that
// manager: which of its faces has this character.
//
// It is asked in the order Windows asks (win/font_cache_skia_win.cc), so that
// a host holding the same fonts as a Windows machine gets the same fallback
// fonts, and so the same pixels: the font without its bold or italic, then
// the families Windows prefers for the character's script and the wide-
// coverage families it probes after them, then -- where Windows asks
// DirectWrite -- the first font the host added that has the character.

#include "third_party/blink/renderer/platform/fonts/font_cache.h"

#include "skia/ext/font_utils.h"
#include "third_party/blink/renderer/platform/fonts/font_description.h"
#include "third_party/blink/renderer/platform/fonts/font_face_creation_params.h"
#include "third_party/blink/renderer/platform/fonts/font_fallback_priority.h"
#include "third_party/blink/renderer/platform/fonts/font_platform_data.h"
#include "third_party/blink/renderer/platform/fonts/simple_font_data.h"
#include "third_party/blink/renderer/platform/fonts/win/font_fallback_win.h"
#include "third_party/blink/renderer/platform/text/character.h"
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

  const SkFontMgr& font_manager = *skia::DefaultFontMgr();
  const auto by_family = [&](const AtomicString& family) -> const SimpleFontData* {
    const FontPlatformData* data =
        GetFontPlatformData(font_description, FontFaceCreationParams(family));
    return data && data->FontContainsCharacter(character)
               ? FontDataFromFontPlatformData(data)
               : nullptr;
  };

  UScriptCode script = USCRIPT_COMMON;
  if (const AtomicString& family = GetFallbackFamily(
          character, font_description.GenericFamily(),
          font_description.Locale(), fallback_priority, font_manager, script);
      !family.empty()) {
    if (const SimpleFontData* font_data = by_family(family)) {
      return font_data;
    }
  }

  // GetFallbackFamilyNameFromHardcodedChoices()'s last resort, the same
  // lists in the same order.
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

  sk_sp<SkTypeface> typeface = font_manager.matchFamilyStyleCharacter(
      nullptr, font_description.SkiaFontStyle(), nullptr, 0, character);
  if (!typeface) {
    return nullptr;
  }
  // By family, so that the face goes through the same creation and caching as
  // one a document named.
  SkString family;
  typeface->getFamilyName(&family);
  return by_family(AtomicString::FromUtf8(family.c_str()));
}

}  // namespace blink

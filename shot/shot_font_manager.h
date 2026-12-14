// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef SHOT_SHOT_FONT_MANAGER_H_
#define SHOT_SHOT_FONT_MANAGER_H_

#include "third_party/skia/include/core/SkFontMgr.h"
#include "third_party/skia/include/core/SkRefCnt.h"

namespace shot {

// A font manager that finds fonts the way `matcher` does -- its families,
// style matching and per-character fallback -- and hands out every typeface
// as Fontations built from the same file, face and variation position.
//
// That makes Fontations the one rasteriser and the one source of metrics on
// every platform: Linux and WebAssembly have no other, and on Windows this is
// what stands between Blink and DirectWrite's own glyphs. A page then lays out
// and draws the same wherever its fonts are the same files.
sk_sp<SkFontMgr> MakeFontationsFontManager(sk_sp<SkFontMgr> matcher);

}  // namespace shot

#endif  // SHOT_SHOT_FONT_MANAGER_H_

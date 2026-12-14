// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef SHOT_SHOT_WASM_FONTS_H_
#define SHOT_SHOT_WASM_FONTS_H_

#include <stdint.h>

#include "base/containers/span.h"
#include "third_party/skia/include/core/SkFontMgr.h"
#include "third_party/skia/include/core/SkRefCnt.h"

namespace shot {

// The fonts of a WebAssembly instance: the ones its host has handed over.
//
// There is no system to ask for a font there. A family a document names is
// matched against this set by name. A generic family, or no family at all, is
// the first font that was added, so that a host can choose the default by
// adding it first. A character none of a document's families has is looked for
// across the whole set, in the order the fonts were added.
//
// Returns the instance's one manager, which the runtime installs as
// skia::DefaultFontMgr().
sk_sp<SkFontMgr> HostFontManager();

// Adds every face of `bytes`, a font file or a collection, and returns how
// many there were. Zero means these are not bytes this engine reads as a font.
int AddHostFont(base::span<const uint8_t> bytes);

// Whether any font has been added. Without one there is nothing to draw
// text with, and Blink treats that as unreachable.
bool HasHostFonts();

}  // namespace shot

#endif  // SHOT_SHOT_WASM_FONTS_H_

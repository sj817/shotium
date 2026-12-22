// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef SHOT_SHOT_WASM_FONTS_H_
#define SHOT_SHOT_WASM_FONTS_H_

#include <stdint.h>

#include <vector>

#include "base/containers/span.h"
#include "third_party/skia/include/core/SkFontMgr.h"
#include "third_party/skia/include/core/SkRefCnt.h"

namespace shot {

// The fonts of a WebAssembly instance: the ones its host has handed over.
//
// There is no system to ask for a font there. A family a document names is
// matched against this set by name. A generic family, or no family at all, is
// the first font that was added, so that a host can choose the default by
// adding it first. Everything else is chosen as on a Linux host with the same
// fonts and fontconfig's default configuration: which font stands in for a
// missing metric-compatible one, and which has a character that none of a
// document's families has.
//
// Returns the instance's one manager, which the runtime installs as
// skia::DefaultFontMgr().
sk_sp<SkFontMgr> HostFontManager();

// Adds every face of `bytes`, a font file or a collection, WOFF and WOFF2
// included, and returns how many there were. Zero means these are not bytes
// this engine reads as a font.
int AddHostFont(base::span<const uint8_t> bytes);

// Fonts the host has and has not handed over yet. Each has a slot, a number
// the host chose. A document is laid out as if every declared font were here,
// and the ones it uses are listed for the host to load and lay out again.
// Fonts keep the order they were declared in, whenever they are loaded, so an
// image does not depend on what was rendered before it.

// Declares face `index` of a file by `outline`: a font holding the tables that
// name and describe the face and map its characters, without its glyphs. The
// engine chooses among such faces exactly as among whole ones.
int DeclareHostFont(int slot, int index, base::span<const uint8_t> outline);

// Declares a web font by its @font-face descriptors: consulted for characters
// nothing else has, and as the default when no other font was declared.
// `family` groups the faces of one family. `ranges` holds first and last code
// points in pairs; none means every character.
void DeclareHostWebFont(int slot,
                        int family,
                        int min_weight,
                        int max_weight,
                        bool italic,
                        base::span<const uint32_t> ranges);

// Supplies a declared font's bytes. False if they are not that font.
bool LoadHostFont(int slot, base::span<const uint8_t> bytes);

// Forgets a declared font the host could not load.
void DropHostFont(int slot);

// The slots the documents laid out since the last clear used and that are not
// loaded.
const std::vector<int>& WantedHostFonts();
void ClearWantedHostFonts();

// Whether there is a font to lay text out with. Without one Blink reaches
// code it treats as unreachable. Asking wants the default web font, if that
// is the only kind declared.
bool HasHostFonts();

}  // namespace shot

#endif  // SHOT_SHOT_WASM_FONTS_H_

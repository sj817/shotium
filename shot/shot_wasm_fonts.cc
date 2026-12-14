// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "shot/shot_wasm_fonts.h"

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/no_destructor.h"
#include "base/strings/string_util.h"
#include "third_party/skia/include/core/SkData.h"
#include "third_party/skia/include/core/SkFontArguments.h"
#include "third_party/skia/include/core/SkFontScanner.h"
#include "third_party/skia/include/core/SkFontStyle.h"
#include "third_party/skia/include/core/SkStream.h"
#include "third_party/skia/include/core/SkString.h"
#include "third_party/skia/include/core/SkTypeface.h"
#include "third_party/skia/include/ports/SkFontMgr_Fontations.h"
#include "third_party/skia/include/ports/SkFontScanner_Fontations.h"

namespace shot {

namespace {

// The faces that share a family name.
class Family final : public SkFontStyleSet {
 public:
  explicit Family(std::string name) : name_(std::move(name)) {}

  const std::string& name() const { return name_; }
  void Add(sk_sp<SkTypeface> face) { faces_.push_back(std::move(face)); }

  // The face nearest `style` that has a glyph for `character`, or the first
  // that has one at all: a family's bold may cover what its regular does not.
  sk_sp<SkTypeface> FaceWith(SkUnichar character, const SkFontStyle& style) {
    sk_sp<SkTypeface> nearest = matchStyleCSS3(style);
    if (nearest && nearest->unicharToGlyph(character)) {
      return nearest;
    }
    for (const sk_sp<SkTypeface>& face : faces_) {
      if (face->unicharToGlyph(character)) {
        return face;
      }
    }
    return nullptr;
  }

  // SkFontStyleSet:
  int count() override { return static_cast<int>(faces_.size()); }
  void getStyle(int index, SkFontStyle* style, SkString* name) override {
    if (style) {
      *style = faces_[static_cast<size_t>(index)]->fontStyle();
    }
    if (name) {
      name->reset();
    }
  }
  sk_sp<SkTypeface> createTypeface(int index) override {
    return faces_[static_cast<size_t>(index)];
  }
  sk_sp<SkTypeface> matchStyle(const SkFontStyle& pattern) override {
    return matchStyleCSS3(pattern);
  }

 private:
  const std::string name_;
  std::vector<sk_sp<SkTypeface>> faces_;
};

// What blink asks for when a document names no family that exists: the CSS
// generic keywords, by way of FontCache's last-resort lookup, and "Sans",
// which it tries after them.
bool IsGenericFamily(std::string_view name) {
  static constexpr std::string_view kGeneric[] = {
      "sans-serif", "serif",    "monospace", "cursive",
      "fantasy",    "system-ui", "math",      "Sans",
  };
  for (std::string_view generic : kGeneric) {
    if (base::EqualsCaseInsensitiveASCII(name, generic)) {
      return true;
    }
  }
  return false;
}

class Manager final : public SkFontMgr {
 public:
  Manager() : loader_(SkFontMgr_New_Fontations_Empty()) {}

  int Add(sk_sp<SkData> data) {
    int faces = 0;
    {
      SkMemoryStream stream(data);
      if (!SkFontScanner_Make_Fontations()->scanFile(&stream, &faces)) {
        return 0;
      }
    }
    int added = 0;
    for (int index = 0; index < faces; ++index) {
      sk_sp<SkTypeface> face = loader_->makeFromData(data, index);
      if (!face) {
        continue;
      }
      SkString name;
      face->getFamilyName(&name);
      Family* family = Find(name.c_str());
      if (!family) {
        families_.push_back(sk_make_sp<Family>(std::string(name.c_str())));
        family = families_.back().get();
      }
      family->Add(std::move(face));
      ++added;
    }
    return added;
  }

 private:
  Family* Find(const char name[]) const {
    if (!name) {
      return nullptr;
    }
    for (const sk_sp<Family>& family : families_) {
      if (base::EqualsCaseInsensitiveASCII(family->name(), name)) {
        return family.get();
      }
    }
    return nullptr;
  }

  // SkFontMgr:
  int onCountFamilies() const override {
    return static_cast<int>(families_.size());
  }
  void onGetFamilyName(int index, SkString* name) const override {
    name->set(families_[static_cast<size_t>(index)]->name().c_str());
  }
  sk_sp<SkFontStyleSet> onCreateStyleSet(int index) const override {
    return families_[static_cast<size_t>(index)];
  }
  sk_sp<SkFontStyleSet> onMatchFamily(const char name[]) const override {
    return sk_ref_sp(Find(name));
  }
  sk_sp<SkTypeface> onMatchFamilyStyle(const char name[],
                                       const SkFontStyle& style) const override {
    Family* family = Find(name);
    if (!family && !families_.empty() && (!name || IsGenericFamily(name))) {
      family = families_.front().get();
    }
    return family ? family->matchStyle(style) : nullptr;
  }
  sk_sp<SkTypeface> onMatchFamilyStyleCharacter(
      const char name[],
      const SkFontStyle& style,
      const char* bcp47[],
      int bcp47_count,
      SkUnichar character) const override {
    if (Family* named = Find(name)) {
      if (sk_sp<SkTypeface> face = named->FaceWith(character, style)) {
        return face;
      }
    }
    for (const sk_sp<Family>& family : families_) {
      if (sk_sp<SkTypeface> face = family->FaceWith(character, style)) {
        return face;
      }
    }
    return nullptr;
  }
  sk_sp<SkTypeface> onMakeFromData(sk_sp<SkData> data,
                                   int ttc_index) const override {
    return loader_->makeFromData(std::move(data), ttc_index);
  }
  sk_sp<SkTypeface> onMakeFromStreamIndex(std::unique_ptr<SkStreamAsset> stream,
                                          int ttc_index) const override {
    return loader_->makeFromStream(std::move(stream), ttc_index);
  }
  sk_sp<SkTypeface> onMakeFromStreamArgs(
      std::unique_ptr<SkStreamAsset> stream,
      const SkFontArguments& arguments) const override {
    return loader_->makeFromStream(std::move(stream), arguments);
  }
  sk_sp<SkTypeface> onMakeFromFile(const char path[],
                                   int ttc_index) const override {
    return loader_->makeFromFile(path, ttc_index);
  }
  sk_sp<SkTypeface> onLegacyMakeTypeface(const char name[],
                                         SkFontStyle style) const override {
    return onMatchFamilyStyle(name, style);
  }

  // Turns bytes into typefaces; it has no fonts of its own.
  const sk_sp<SkFontMgr> loader_;
  std::vector<sk_sp<Family>> families_;
};

Manager& GetManager() {
  static base::NoDestructor<sk_sp<Manager>> manager(sk_make_sp<Manager>());
  return **manager;
}

}  // namespace

sk_sp<SkFontMgr> HostFontManager() {
  return sk_ref_sp<SkFontMgr>(&GetManager());
}

int AddHostFont(base::span<const uint8_t> bytes) {
  return GetManager().Add(SkData::MakeWithCopy(bytes.data(), bytes.size()));
}

}  // namespace shot

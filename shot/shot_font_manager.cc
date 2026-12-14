// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "shot/shot_font_manager.h"

#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "base/synchronization/lock.h"
#include "base/thread_annotations.h"
#include "third_party/skia/include/core/SkData.h"
#include "third_party/skia/include/core/SkFontArguments.h"
#include "third_party/skia/include/core/SkFontStyle.h"
#include "third_party/skia/include/core/SkSpan.h"
#include "third_party/skia/include/core/SkStream.h"
#include "third_party/skia/include/core/SkString.h"
#include "third_party/skia/include/core/SkTypeface.h"
#include "third_party/skia/include/ports/SkTypeface_fontations.h"

namespace shot {

namespace {

using Coordinate = SkFontArguments::VariationPosition::Coordinate;

// The file behind `stream` as SkData, without copying it. A platform's stream
// over an installed font is a view of the mapping it already holds -- on
// Windows, DirectWrite's -- and copying it would cost the whole file per face:
// Microsoft YaHei is 19 MB. The data owns the stream, and so the mapping.
sk_sp<const SkData> FileData(std::unique_ptr<SkStreamAsset> stream) {
  const size_t size = stream->getLength();
  const void* base = stream->getMemoryBase();
  if (!base || !size) {
    return SkData::MakeFromStream(stream.get(), size);
  }
  return SkData::MakeWithProc(
      base, size,
      [](const void*, void* context) {
        delete static_cast<SkStreamAsset*>(context);
      },
      stream.release());
}

class FontationsFontManager final : public SkFontMgr {
 public:
  explicit FontationsFontManager(sk_sp<SkFontMgr> matcher)
      : matcher_(std::move(matcher)) {}

  // The Fontations typeface for what the matcher returned. One per platform
  // typeface, so a face keeps one identity -- Blink caches shaping and
  // metrics by SkTypefaceID. A face Fontations cannot open stays the
  // platform's own rather than going missing.
  sk_sp<SkTypeface> Convert(sk_sp<SkTypeface> platform) const {
    if (!platform) {
      return nullptr;
    }
    base::AutoLock lock(lock_);
    auto it = converted_.find(platform->uniqueID());
    if (it != converted_.end()) {
      return it->second.fontations;
    }
    sk_sp<SkTypeface> fontations = Make(*platform);
    if (!fontations) {
      fontations = platform;
    }
    // The platform typeface stays referenced so that its ID, the key, is
    // never handed to another face.
    converted_.emplace(platform->uniqueID(), Entry{platform, fontations});
    return fontations;
  }

 protected:
  int onCountFamilies() const override { return matcher_->countFamilies(); }
  void onGetFamilyName(int index, SkString* name) const override {
    matcher_->getFamilyName(index, name);
  }
  sk_sp<SkFontStyleSet> onCreateStyleSet(int index) const override {
    return Wrap(matcher_->createStyleSet(index));
  }
  sk_sp<SkFontStyleSet> onMatchFamily(const char name[]) const override {
    return Wrap(matcher_->matchFamily(name));
  }
  sk_sp<SkTypeface> onMatchFamilyStyle(const char name[],
                                       const SkFontStyle& style) const override {
    return Convert(matcher_->matchFamilyStyle(name, style));
  }
  sk_sp<SkTypeface> onMatchFamilyStyleCharacter(
      const char name[],
      const SkFontStyle& style,
      const char* bcp47[],
      int bcp47_count,
      SkUnichar character) const override {
    return Convert(matcher_->matchFamilyStyleCharacter(name, style, bcp47,
                                                       bcp47_count, character));
  }
  sk_sp<SkTypeface> onLegacyMakeTypeface(const char name[],
                                         SkFontStyle style) const override {
    return Convert(matcher_->legacyMakeTypeface(name, style));
  }

  // Web fonts and fonts named by path: Fontations directly, as on Linux.
  sk_sp<SkTypeface> onMakeFromData(sk_sp<SkData> data,
                                   int ttc_index) const override {
    return SkTypeface_Make_Fontations(
        std::move(data), SkFontArguments().setCollectionIndex(ttc_index));
  }
  sk_sp<SkTypeface> onMakeFromStreamIndex(std::unique_ptr<SkStreamAsset> stream,
                                          int ttc_index) const override {
    return SkTypeface_Make_Fontations(
        FileData(std::move(stream)),
        SkFontArguments().setCollectionIndex(ttc_index));
  }
  sk_sp<SkTypeface> onMakeFromStreamArgs(
      std::unique_ptr<SkStreamAsset> stream,
      const SkFontArguments& args) const override {
    return SkTypeface_Make_Fontations(FileData(std::move(stream)), args);
  }
  sk_sp<SkTypeface> onMakeFromFile(const char path[],
                                   int ttc_index) const override {
    sk_sp<SkData> data = SkData::MakeFromFileName(path);
    if (!data) {
      return nullptr;
    }
    return onMakeFromData(std::move(data), ttc_index);
  }

 private:
  class StyleSet final : public SkFontStyleSet {
   public:
    StyleSet(sk_sp<SkFontStyleSet> platform,
             sk_sp<const FontationsFontManager> manager)
        : platform_(std::move(platform)), manager_(std::move(manager)) {}

    int count() override { return platform_->count(); }
    void getStyle(int index, SkFontStyle* style, SkString* name) override {
      platform_->getStyle(index, style, name);
    }
    sk_sp<SkTypeface> createTypeface(int index) override {
      return manager_->Convert(platform_->createTypeface(index));
    }
    sk_sp<SkTypeface> matchStyle(const SkFontStyle& pattern) override {
      return manager_->Convert(platform_->matchStyle(pattern));
    }

   private:
    const sk_sp<SkFontStyleSet> platform_;
    const sk_sp<const FontationsFontManager> manager_;
  };

  struct Entry {
    sk_sp<SkTypeface> platform;
    sk_sp<SkTypeface> fontations;
  };

  sk_sp<SkFontStyleSet> Wrap(sk_sp<SkFontStyleSet> platform) const {
    if (!platform) {
      return nullptr;
    }
    return sk_make_sp<StyleSet>(std::move(platform), sk_ref_sp(this));
  }

  // The same file, face and position in variation space: a variable system
  // font -- Bahnschrift, Segoe UI Variable -- is matched to a named instance.
  static sk_sp<SkTypeface> Make(const SkTypeface& platform) {
    int ttc_index = 0;
    std::unique_ptr<SkStreamAsset> stream = platform.openStream(&ttc_index);
    if (!stream) {
      return nullptr;
    }
    SkFontArguments args;
    args.setCollectionIndex(ttc_index);
    std::vector<Coordinate> position;
    const int axes = platform.getVariationDesignPosition({});
    if (axes > 0) {
      position.resize(static_cast<size_t>(axes));
      if (platform.getVariationDesignPosition(position) == axes) {
        args.setVariationDesignPosition({position.data(), axes});
      }
    }
    return SkTypeface_Make_Fontations(FileData(std::move(stream)), args);
  }

  const sk_sp<SkFontMgr> matcher_;
  mutable base::Lock lock_;
  mutable std::map<SkTypefaceID, Entry> converted_ GUARDED_BY(lock_);
};

}  // namespace

sk_sp<SkFontMgr> MakeFontationsFontManager(sk_sp<SkFontMgr> matcher) {
  return sk_make_sp<FontationsFontManager>(std::move(matcher));
}

}  // namespace shot

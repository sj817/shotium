// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "shot/shot_wasm_fonts.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/no_destructor.h"
#include "base/strings/string_util.h"
#include "third_party/blink/renderer/platform/fonts/font_cache.h"
#include "third_party/blink/renderer/platform/fonts/web_font_decoder.h"
#include "third_party/blink/renderer/platform/fonts/win/font_fallback_win.h"
#include "third_party/blink/renderer/platform/wtf/shared_buffer.h"
#include "third_party/skia/include/core/SkData.h"
#include "third_party/skia/include/core/SkFontArguments.h"
#include "third_party/skia/include/core/SkFontScanner.h"
#include "third_party/skia/include/core/SkFontStyle.h"
#include "third_party/skia/include/core/SkStream.h"
#include "third_party/skia/include/core/SkString.h"
#include "third_party/skia/include/core/SkTypeface.h"
#include "third_party/skia/include/ports/SkFontMgr_Fontations.h"
#include "third_party/skia/include/ports/SkFontScanner_Fontations.h"
#include "third_party/skia/include/ports/SkTypeface_fontations.h"

namespace shot {

namespace {

// The faces that share a family name.
class Family final : public SkFontStyleSet {
 public:
  explicit Family(std::string name) : name_(std::move(name)) {}

  const std::string& name() const { return name_; }
  void Add(sk_sp<SkTypeface> face) { faces_.push_back(std::move(face)); }

  // Puts `whole` where `face` was, or takes `face` out if `whole` is null.
  bool Replace(const SkTypeface* face, sk_sp<SkTypeface> whole) {
    const auto it = std::ranges::find(faces_, face, &sk_sp<SkTypeface>::get);
    if (it == faces_.end()) {
      return false;
    }
    if (whole) {
      *it = std::move(whole);
    } else {
      faces_.erase(it);
    }
    return true;
  }

  // Whether a document naming `name` means this family: its own name, or any
  // other its fonts give in their name tables -- the localized ones a page
  // may use, such as 微软雅黑, which DirectWrite also answers to.
  bool Named(std::string_view name) const {
    if (base::EqualsCaseInsensitiveASCII(name_, name)) {
      return true;
    }
    for (const std::string& alias : aliases_) {
      if (base::EqualsCaseInsensitiveASCII(alias, name)) {
        return true;
      }
    }
    return false;
  }
  void AddAlias(std::string alias) {
    if (!Named(alias)) {
      aliases_.push_back(std::move(alias));
    }
  }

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
  std::vector<std::string> aliases_;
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

// The bytes of a font as an sfnt: WOFF and WOFF2 are unpacked, by the decoder
// a document's web fonts go through.
sk_sp<SkData> ToSfnt(base::span<const uint8_t> bytes) {
  const bool packed = bytes.size() > 4 && bytes[0] == 'w' && bytes[1] == 'O' &&
                      bytes[2] == 'F' && (bytes[3] == 'F' || bytes[3] == '2');
  if (!packed) {
    return SkData::MakeWithCopy(bytes.data(), bytes.size());
  }
  scoped_refptr<blink::SharedBuffer> buffer =
      blink::SharedBuffer::Create(bytes);
  auto decoded = blink::DecodedWebFont::Create(buffer.get());
  if (!decoded.has_value()) {
    return nullptr;
  }
  int index = 0;
  std::unique_ptr<SkStreamAsset> stream =
      decoded->sk_typeface->openStream(&index);
  return stream ? SkData::MakeFromStream(stream.get(), stream->getLength())
                : nullptr;
}

// One face, or one named instance of a variable face, of a file.
struct FaceRecord {
  int slot;
  int index;
  SkFontScanner::VariationPosition position;
  sk_sp<SkTypeface> face;
};

sk_sp<SkTypeface> MakeFace(const sk_sp<SkData>& data,
                           int index,
                           const SkFontScanner::VariationPosition& position) {
  SkFontArguments args;
  args.setCollectionIndex(index);
  if (!position.empty()) {
    args.setVariationDesignPosition(
        {position.data(), static_cast<int>(position.size())});
  }
  return SkTypeface_Make_Fontations(data, args);
}

// A font known by its @font-face descriptors.
struct WebFont {
  int slot;
  int family;
  int min_weight;
  int max_weight;
  bool italic;
  std::vector<std::pair<uint32_t, uint32_t>> ranges;
  sk_sp<SkTypeface> face;
  // Of a variable font, the face at each weight asked for.
  std::map<int, sk_sp<SkTypeface>> weights;

  bool Covers(SkUnichar character) const {
    // The declared range holds even where the file has more, or the choice
    // would change once the file is here.
    const uint32_t value = static_cast<uint32_t>(character);
    const bool declared =
        ranges.empty() || std::ranges::any_of(ranges, [value](const auto& range) {
          return value >= range.first && value <= range.second;
        });
    return declared && (!face || face->unicharToGlyph(character) != 0);
  }

  // How far this face is from `style`; smaller is nearer. Slant first, then
  // weight, the lighter side first below 500 as CSS has it.
  int Distance(const SkFontStyle& style) const {
    const bool wants_italic = style.slant() != SkFontStyle::kUpright_Slant;
    const int nearest = std::clamp(style.weight(), min_weight, max_weight);
    int distance = std::abs(nearest - style.weight()) * 2;
    const bool lighter = nearest < style.weight();
    if (distance && lighter != (style.weight() <= 500)) {
      distance += 2000;
    }
    return distance + (wants_italic != italic ? 10000 : 0);
  }

  sk_sp<SkTypeface> At(const SkFontStyle& style) {
    if (min_weight == max_weight) {
      return face;
    }
    const int weight = std::clamp(style.weight(), min_weight, max_weight);
    sk_sp<SkTypeface>& instance = weights[weight];
    if (!instance) {
      const SkFontArguments::VariationPosition::Coordinate coordinate = {
          SkSetFourByteTag('w', 'g', 'h', 't'), static_cast<float>(weight)};
      SkFontArguments args;
      args.setVariationDesignPosition({&coordinate, 1});
      instance = face->makeClone(args);
      if (!instance) {
        instance = face;
      }
    }
    return instance;
  }
};

class Manager final : public SkFontMgr {
 public:
  Manager() : loader_(SkFontMgr_New_Fontations_Empty()) {}

  int Add(const sk_sp<SkData>& data) { return AddFaces(data, -1, 0); }

  int Declare(int slot, int index, const sk_sp<SkData>& outline) {
    return AddFaces(outline, slot, index);
  }

  void DeclareWebFont(WebFont font) { web_fonts_.push_back(std::move(font)); }

  bool Load(int slot, const sk_sp<SkData>& data) {
    bool loaded = false;
    for (auto it = pending_.begin(); it != pending_.end();) {
      if (it->slot != slot) {
        ++it;
        continue;
      }
      sk_sp<SkTypeface> whole = MakeFace(data, it->index, it->position);
      if (!whole) {
        return false;
      }
      Replace(it->face, std::move(whole));
      it = pending_.erase(it);
      loaded = true;
    }
    for (WebFont& font : web_fonts_) {
      if (font.slot == slot) {
        font.face = MakeFace(data, 0, {});
        loaded = !!font.face;
      }
    }
    return loaded;
  }

  void Drop(int slot) {
    std::erase_if(pending_, [&](const FaceRecord& record) {
      if (record.slot != slot) {
        return false;
      }
      Replace(record.face, nullptr);
      return true;
    });
    std::erase_if(families_, [](const sk_sp<Family>& family) {
      return family->count() == 0;
    });
    std::erase_if(web_fonts_,
                  [slot](const WebFont& font) { return font.slot == slot; });
  }

  // Blink is about to use this typeface, rather than only consider it.
  void Used(SkTypefaceID id) {
    if (pending_.empty()) {
      return;
    }
    for (const FaceRecord& record : pending_) {
      if (record.face->uniqueID() == id) {
        Want(record.slot);
        return;
      }
    }
  }

  bool HasFonts() {
    if (!families_.empty()) {
      return true;
    }
    DefaultWebFace(SkFontStyle());
    return std::ranges::any_of(
        web_fonts_, [](const WebFont& font) { return !!font.face; });
  }

  std::vector<int>& wanted() { return wanted_; }

 private:
  void Want(int slot) const {
    if (std::ranges::find(wanted_, slot) == wanted_.end()) {
      wanted_.push_back(slot);
    }
  }

  void Replace(const sk_sp<SkTypeface>& face, sk_sp<SkTypeface> whole) {
    for (const sk_sp<Family>& family : families_) {
      if (family->Replace(face.get(), whole)) {
        return;
      }
    }
  }

  // Every face in the file, and of a variable font every named instance, as
  // DirectWrite and fontconfig list them: a document asking for weight 400
  // of Noto Sans SC gets its Regular instance, not the Thin one the font
  // happens to default to. With a slot these are a declared font's, `data` is
  // its outline, and `declared_index` is the face's place in the real file.
  int AddFaces(const sk_sp<SkData>& data, int slot, int declared_index) {
    const std::unique_ptr<SkFontScanner> scanner =
        SkFontScanner_Make_Fontations();
    int faces = 0;
    {
      SkMemoryStream stream(data);
      if (!scanner->scanFile(&stream, &faces)) {
        return 0;
      }
    }
    int added = 0;
    for (int index = 0; index < faces; ++index) {
      int instances = 0;
      {
        SkMemoryStream stream(data);
        if (!scanner->scanFace(&stream, index, &instances)) {
          continue;
        }
      }
      for (int instance = instances > 0 ? 1 : 0; instance <= instances;
           ++instance) {
        SkFontScanner::VariationPosition position;
        if (instance > 0) {
          SkMemoryStream stream(data);
          SkString instance_name;
          SkFontStyle style;
          bool fixed_pitch = false;
          SkFontScanner::AxisDefinitions axes;
          if (!scanner->scanInstance(&stream, index, instance, &instance_name,
                                     &style, &fixed_pitch, &axes, &position)) {
            continue;
          }
        }
        sk_sp<SkTypeface> face = MakeFace(data, index, position);
        if (!face) {
          continue;
        }
        if (slot >= 0) {
          pending_.push_back({slot, declared_index, std::move(position), face});
        }
        AddFace(std::move(face));
        ++added;
      }
    }
    return added;
  }

  void AddFace(sk_sp<SkTypeface> face) {
    SkString name;
    face->getFamilyName(&name);
    Family* family = Find(name.c_str());
    if (!family) {
      families_.push_back(sk_make_sp<Family>(std::string(name.c_str())));
      family = families_.back().get();
    }
    SkTypeface::LocalizedStrings* names = face->createFamilyNameIterator();
    SkTypeface::LocalizedString alias;
    while (names->next(&alias)) {
      if (alias.fString.size()) {
        family->AddAlias(std::string(alias.fString.c_str()));
      }
    }
    names->unref();
    family->Add(std::move(face));
  }

  Family* Find(const char name[]) const {
    if (!name) {
      return nullptr;
    }
    for (const sk_sp<Family>& family : families_) {
      if (family->Named(name)) {
        return family.get();
      }
    }
    return nullptr;
  }

  // The web font for `character`: of the first family that covers it, the
  // face nearest `style`. One not loaded yet is wanted, and answers null.
  sk_sp<SkTypeface> WebFaceFor(SkUnichar character,
                               const SkFontStyle& style) const {
    WebFont* best = nullptr;
    for (WebFont& font : web_fonts_) {
      if ((best && best->family != font.family) || !font.Covers(character)) {
        continue;
      }
      if (!best || font.Distance(style) < best->Distance(style)) {
        best = &font;
      }
    }
    if (!best) {
      return nullptr;
    }
    if (!best->face) {
      Want(best->slot);
      return nullptr;
    }
    return best->At(style);
  }

  // What a generic family is when web fonts are all there is: the one for a
  // space, which Blink needs of a document's first font. Until it is loaded
  // any other stands in.
  sk_sp<SkTypeface> DefaultWebFace(const SkFontStyle& style) const {
    if (sk_sp<SkTypeface> face = WebFaceFor(' ', style)) {
      return face;
    }
    for (WebFont& font : web_fonts_) {
      if (font.face) {
        return font.At(style);
      }
    }
    if (wanted_.empty() && !web_fonts_.empty()) {
      Want(web_fonts_.front().slot);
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
    if (Family* family = Find(name)) {
      return family->matchStyle(style);
    }
    if (name && !IsGenericFamily(name)) {
      return nullptr;
    }
    return families_.empty() ? DefaultWebFace(style)
                             : families_.front()->matchStyle(style);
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
    return WebFaceFor(character, style);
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
  // The faces in families_ that are still outlines.
  std::vector<FaceRecord> pending_;
  // Matching is const in SkFontMgr, and is where these two change.
  mutable std::vector<WebFont> web_fonts_;
  mutable std::vector<int> wanted_;
};

Manager& GetManager() {
  static base::NoDestructor<sk_sp<Manager>> manager(sk_make_sp<Manager>());
  return **manager;
}

}  // namespace

sk_sp<SkFontMgr> HostFontManager() {
  return sk_ref_sp<SkFontMgr>(&GetManager());
}

namespace {

// The fonts changed: everything Blink concluded from them is stale.
void FontsChanged() {
  blink::ResetFallbackFamilies();
  blink::FontCache::Get().Invalidate();
}

}  // namespace

int AddHostFont(base::span<const uint8_t> bytes) {
  sk_sp<SkData> data = ToSfnt(bytes);
  const int added = data ? GetManager().Add(data) : 0;
  if (added) {
    FontsChanged();
  }
  return added;
}

int DeclareHostFont(int slot, int index, base::span<const uint8_t> outline) {
  blink::FontCache::SetTypefaceUsedCallback(
      [](SkTypefaceID id) { GetManager().Used(id); });
  return GetManager().Declare(
      slot, index, SkData::MakeWithCopy(outline.data(), outline.size()));
}

void DeclareHostWebFont(int slot,
                        int family,
                        int min_weight,
                        int max_weight,
                        bool italic,
                        base::span<const uint32_t> ranges) {
  WebFont font{slot, family, min_weight, max_weight, italic};
  for (size_t i = 0; i + 1 < ranges.size(); i += 2) {
    font.ranges.emplace_back(ranges[i], ranges[i + 1]);
  }
  GetManager().DeclareWebFont(std::move(font));
}

bool LoadHostFont(int slot, base::span<const uint8_t> bytes) {
  sk_sp<SkData> data = ToSfnt(bytes);
  const bool loaded = data && GetManager().Load(slot, data);
  FontsChanged();
  return loaded;
}

void DropHostFont(int slot) {
  GetManager().Drop(slot);
  FontsChanged();
}

const std::vector<int>& WantedHostFonts() {
  return GetManager().wanted();
}

void ClearWantedHostFonts() {
  // An outline that was wanted and never loaded is in Blink's caches, where
  // the next document would find it without asking again.
  if (!GetManager().wanted().empty()) {
    GetManager().wanted().clear();
    FontsChanged();
  }
}

bool HasHostFonts() {
  return GetManager().HasFonts();
}

}  // namespace shot

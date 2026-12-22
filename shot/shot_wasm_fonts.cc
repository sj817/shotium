// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "shot/shot_wasm_fonts.h"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "base/no_destructor.h"
#include "base/strings/string_util.h"
#include "third_party/blink/renderer/platform/fonts/font_cache.h"
#include "third_party/blink/renderer/platform/fonts/web_font_decoder.h"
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

// Families fontconfig's default configuration prefers for text that names none,
// best first: the sans-serif lists of its 60-latin.conf and 65-nonlatin.conf.
int SansPreference(std::string_view name) {
  static constexpr std::string_view kPreferred[] = {
      "Noto Sans", "DejaVu Sans", "Verdana", "Arial", "Albany AMT",
      "Luxi Sans", "Nimbus Sans L", "Nimbus Sans", "Helvetica",
      "Lucida Sans Unicode", "BPG Glaho International", "Tahoma", "Nachlieli",
      "Yudit Unicode", "Kerkis", "ArmNet Helvetica", "Artsounk", "BPG UTF8 M",
      "Waree", "Loma", "Garuda", "Umpush", "Saysettha Unicode",
      "JG Lao Old Arial", "GF Zemen Unicode", "Pigiarniq", "B Davat",
      "B Compset", "Kacst-Qr", "Urdu Nastaliq Unicode", "Raghindi",
      "Mukti Narrow", "padmaa", "Hapax Berbère", "MS Gothic",
      "UmePlus P Gothic", "Microsoft YaHei", "Microsoft JhengHei",
      "WenQuanYi Zen Hei", "WenQuanYi Bitmap Song", "AR PL ShanHeiSun Uni",
      "AR PL New Sung", "Hiragino Sans", "PingFang SC", "PingFang TC",
      "PingFang HK", "Hiragino Sans CNS", "Hiragino Sans GB",
      "MgOpen Moderna", "MgOpen Modata", "MgOpen Cosmetica", "VL Gothic",
      "IPAMonaGothic", "IPAGothic", "Sazanami Gothic", "Kochi Gothic",
      "AR PL KaitiM GB", "AR PL KaitiM Big5", "AR PL SungtiL GB",
      "AR PL Mingti2L Big5", "ＭＳ ゴシック", "ZYSong18030", "NanumGothic",
      "UnDotum", "Baekmuk Dotum", "Baekmuk Gulim", "Apple SD Gothic Neo",
      "KacstQura", "Lohit Bengali", "Lohit Gujarati", "Lohit Hindi",
      "Lohit Marathi", "Lohit Maithili", "Lohit Kashmiri", "Lohit Konkani",
      "Lohit Nepali", "Lohit Sindhi", "Lohit Punjabi", "Lohit Tamil", "Meera",
      "Lohit Malayalam", "Lohit Kannada", "Lohit Telugu", "Lohit Oriya",
      "LKLUG",
  };
  const auto* const it =
      std::ranges::find_if(kPreferred, [name](std::string_view preferred) {
        return base::EqualsCaseInsensitiveASCII(preferred, name);
      });
  return static_cast<int>(it - std::begin(kPreferred));
}

// The same for emoji, from 60-generic.conf.
int EmojiPreference(std::string_view name) {
  static constexpr std::string_view kPreferred[] = {
      "Noto Color Emoji",    "Apple Color Emoji", "Segoe UI Emoji",
      "Twitter Color Emoji", "EmojiOne Mozilla",  "Emoji Two",
      "JoyPixels",           "Emoji One",         "Noto Emoji",
      "Android Emoji",
  };
  const auto* const it =
      std::ranges::find_if(kPreferred, [name](std::string_view preferred) {
        return base::EqualsCaseInsensitiveASCII(preferred, name);
      });
  return static_cast<int>(it - std::begin(kPreferred));
}

// Families Linux takes for one another when the one named is absent: the
// classes of Skia's SkFontConfigInterface_direct.cpp, and no others.
std::vector<std::string_view> InterchangeableWith(std::string_view name) {
  static constexpr std::string_view kClasses[][5] = {
      {"Arial", "Arimo", "Liberation Sans"},
      {"Times New Roman", "Tinos", "Liberation Serif"},
      {"Courier New", "Cousine", "Liberation Mono"},
      {"Symbol", "Symbol Neu"},
      {"MS PGothic", "ＭＳ Ｐゴシック", "Noto Sans CJK JP", "IPAPGothic", "MotoyaG04Gothic"},
      {"MS Gothic", "ＭＳ ゴシック", "Noto Sans Mono CJK JP", "IPAGothic", "MotoyaG04GothicMono"},
      {"MS PMincho", "ＭＳ Ｐ明朝", "Noto Serif CJK JP", "IPAPMincho", "MotoyaG04Mincho"},
      {"MS Mincho", "ＭＳ 明朝", "Noto Serif CJK JP", "IPAMincho", "MotoyaG04MinchoMono"},
      {"Simsun", "宋体", "Noto Serif CJK SC", "MSung GB18030", "Song ASC"},
      {"NSimsun", "新宋体", "Noto Serif CJK SC", "MSung GB18030", "N Song ASC"},
      {"Simhei", "黑体", "Noto Sans CJK SC", "MYingHeiGB18030", "MYingHeiB5HK"},
      {"PMingLiU", "新細明體", "Noto Serif CJK TC", "MSung B5HK"},
      {"MingLiU", "細明體", "Noto Serif CJK TC", "MSung B5HK"},
      {"PMingLiU_HKSCS", "新細明體_HKSCS", "Noto Serif CJK TC", "MSung B5HK"},
      {"MingLiU_HKSCS", "細明體_HKSCS", "Noto Serif CJK TC", "MSung B5HK"},
      {"Cambria", "Caladea"},
      {"Calibri", "Carlito"},
  };
  std::vector<std::string_view> names;
  for (const auto& members : kClasses) {
    if (std::ranges::any_of(members, [name](std::string_view member) {
          return base::EqualsCaseInsensitiveASCII(member, name);
        })) {
      for (std::string_view member : members) {
        if (!member.empty()) {
          names.push_back(member);
        }
      }
      break;
    }
  }
  return names;
}

// A CSS weight on fontconfig's scale, on which it measures distances.
int FontconfigWeight(int weight) {
  static constexpr std::pair<int, int> kScale[] = {
      {100, 0},   {200, 40},  {300, 50},  {350, 55},  {380, 75},  {400, 80},
      {500, 100}, {600, 180}, {700, 200}, {800, 205}, {900, 210}, {1000, 215},
  };
  for (size_t i = 1; i < std::size(kScale); ++i) {
    if (weight < kScale[i].first) {
      const auto& [from, low] = kScale[i - 1];
      const auto& [to, high] = kScale[i];
      return low + std::max(weight - from, 0) * (high - low) / (to - from);
    }
  }
  return kScale[std::size(kScale) - 1].second;
}

// How far a face is from `wanted` as fontconfig has it: slant decides, then
// weight, then width.
std::tuple<int, int, int> StyleDistance(const SkFontStyle& face,
                                        const SkFontStyle& wanted) {
  const auto slant = [](const SkFontStyle& style) {
    return style.slant() == SkFontStyle::kUpright_Slant  ? 0
           : style.slant() == SkFontStyle::kItalic_Slant ? 100
                                                         : 110;
  };
  return {std::abs(slant(face) - slant(wanted)),
          std::abs(FontconfigWeight(face.weight()) -
                   FontconfigWeight(wanted.weight())),
          std::abs(face.width() - wanted.width())};
}

// The CJK languages fontconfig tells fonts apart by; every other language's
// text falls back in one order.
enum class Cjk { kNone, kJapanese, kSimplified, kKorean, kTraditional };

Cjk CjkLanguage(std::string_view locale) {
  const auto starts = [locale](std::string_view prefix) {
    return base::StartsWith(locale, prefix,
                            base::CompareCase::INSENSITIVE_ASCII);
  };
  if (starts("ja")) {
    return Cjk::kJapanese;
  }
  if (starts("ko")) {
    return Cjk::kKorean;
  }
  if (starts("zh-tw") || starts("zh-hk") || starts("zh-mo") ||
      starts("zh-hant")) {
    return Cjk::kTraditional;
  }
  return starts("zh") ? Cjk::kSimplified : Cjk::kNone;
}

// Whether a font is for `language`. A font that declares one CJK code page is
// for that language alone; any other is for those whose characters it has.
bool IsFontFor(const SkTypeface& face, Cjk language) {
  uint8_t pages[4] = {};
  constexpr size_t kCodePageRange1 = 78;
  if (face.getTableData(SkSetFourByteTag('O', 'S', '/', '2'), kCodePageRange1,
                        sizeof(pages), pages) == sizeof(pages)) {
    // Bits 17 to 20: Japanese, Simplified Chinese, Korean, Traditional.
    const int declared = (pages[1] >> 1) & 0xf;
    if (declared && !(declared & (declared - 1))) {
      return declared == 1 << (static_cast<int>(language) - 1);
    }
  }
  static constexpr SkUnichar kSample[][2] = {
      {0, 0}, {0x3042, 0x51E6}, {0x4EEC, 0x9F99}, {0xD55C, 0xAE00},
      {0x5011, 0x9F8D}};
  return std::ranges::all_of(kSample[static_cast<int>(language)],
                             [&face](SkUnichar character) {
                               return face.unicharToGlyph(character) != 0;
                             });
}

// Noto's CJK fonts all have every CJK language, and their own configuration
// file names the one for each.
std::string_view NotoCjkFor(Cjk language, std::string_view locale) {
  if (base::StartsWith(locale, "zh-hk", base::CompareCase::INSENSITIVE_ASCII)) {
    return "Noto Sans CJK HK";
  }
  static constexpr std::string_view kNames[] = {
      "", "Noto Sans CJK JP", "Noto Sans CJK SC", "Noto Sans CJK KR",
      "Noto Sans CJK TC"};
  return kNames[static_cast<int>(language)];
}

// The faces that share a family name.
class Family final : public SkFontStyleSet {
 public:
  explicit Family(std::string name) : name_(std::move(name)) {}

  const std::string& name() const { return name_; }
  // `serial` counts every face added, whatever its family.
  void Add(sk_sp<SkTypeface> face, int serial) {
    faces_.push_back(std::move(face));
    serials_.push_back(serial);
  }
  int serial(int index) const { return serials_[static_cast<size_t>(index)]; }
  const std::vector<sk_sp<SkTypeface>>& faces() const { return faces_; }

  // Puts `whole` where `face` was, or takes `face` out if `whole` is null.
  bool Replace(const SkTypeface* face, sk_sp<SkTypeface> whole) {
    const auto it = std::ranges::find(faces_, face, &sk_sp<SkTypeface>::get);
    if (it == faces_.end()) {
      return false;
    }
    if (whole) {
      *it = std::move(whole);
    } else {
      serials_.erase(serials_.begin() + (it - faces_.begin()));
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
    const auto nearest =
        std::ranges::min_element(faces_, {}, [&](const auto& face) {
          return StyleDistance(face->fontStyle(), pattern);
        });
    return nearest == faces_.end() ? nullptr : *nearest;
  }

 private:
  const std::string name_;
  std::vector<std::string> aliases_;
  std::vector<sk_sp<SkTypeface>> faces_;
  std::vector<int> serials_;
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
    family->Add(std::move(face), next_serial_++);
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

  // The font Linux falls back on for `character`: gfx::GetFallbackFontForChar(),
  // which takes the first with the character out of FcFontSort()'s order. That
  // is the best font for the language, and after it all of them by preference,
  // then nearness to a regular style, then the order they were found in.
  sk_sp<SkTypeface> InstalledFaceFor(SkUnichar character,
                                     std::string_view locale) const {
    const bool emoji =
        base::EqualsCaseInsensitiveASCII(locale, blink::kColorEmojiLocale);
    const Cjk language = CjkLanguage(locale);
    using Rank = std::tuple<int, std::tuple<int, int, int>, int>;
    constexpr int kLast = std::numeric_limits<int>::max();
    const Rank unranked{kLast, {}, kLast};
    Rank best_rank = unranked;
    Rank language_rank = unranked;
    sk_sp<SkTypeface> best;
    sk_sp<SkTypeface> for_language;
    for (const sk_sp<Family>& family : families_) {
      int preference = emoji ? EmojiPreference(family->name())
                             : SansPreference(family->name());
      if (language != Cjk::kNone && family->Named(NotoCjkFor(language, locale))) {
        preference = -1;
      }
      for (int index = 0; index < family->count(); ++index) {
        const sk_sp<SkTypeface>& face =
            family->faces()[static_cast<size_t>(index)];
        const Rank rank{preference,
                        StyleDistance(face->fontStyle(), SkFontStyle()),
                        family->serial(index)};
        if (rank < best_rank && face->unicharToGlyph(character)) {
          best_rank = rank;
          best = face;
        }
        if (language != Cjk::kNone && rank < language_rank &&
            IsFontFor(*face, language)) {
          language_rank = rank;
          for_language = face;
        }
      }
    }
    return for_language && for_language->unicharToGlyph(character)
               ? for_language
               : best;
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
    if (name) {
      for (std::string_view other : InterchangeableWith(name)) {
        if (Family* family = Find(std::string(other).c_str())) {
          return family->matchStyle(style);
        }
      }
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
    const std::string_view locale = bcp47_count > 0 ? bcp47[0] : "";
    if (sk_sp<SkTypeface> face = InstalledFaceFor(character, locale)) {
      return face;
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
  int next_serial_ = 0;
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

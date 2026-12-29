/* MPL 2.0 - webrender/font_engine
 *
 * Реализация движка шрифтов FreeType2 с LRU-кэшем глифов и сглаженной
 * растеризацией UTF-8 текста в SWGL Framebuffer.
 */
#include "webrender/font_engine.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <mutex>

#include "webrender/swgl.hpp"

#ifdef FFCPP_HAS_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#endif

namespace webrender::fonts {

namespace {

std::vector<uint32_t> DecodeUtf8Codepoints(std::string_view s) {
  std::vector<uint32_t> out;
  size_t i = 0;
  while (i < s.size()) {
    uint8_t c = static_cast<uint8_t>(s[i]);
    if (c < 0x80) {
      out.push_back(c);
      ++i;
    } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
      uint32_t cp = ((c & 0x1Fu) << 6) | (static_cast<uint8_t>(s[i + 1]) & 0x3Fu);
      out.push_back(cp);
      i += 2;
    } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
      uint32_t cp = ((c & 0x0Fu) << 12) |
                    ((static_cast<uint8_t>(s[i + 1]) & 0x3Fu) << 6) |
                    (static_cast<uint8_t>(s[i + 2]) & 0x3Fu);
      out.push_back(cp);
      i += 3;
    } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
      uint32_t cp = ((c & 0x07u) << 18) |
                    ((static_cast<uint8_t>(s[i + 1]) & 0x3Fu) << 12) |
                    ((static_cast<uint8_t>(s[i + 2]) & 0x3Fu) << 6) |
                    (static_cast<uint8_t>(s[i + 3]) & 0x3Fu);
      out.push_back(cp);
      i += 4;
    } else {
      out.push_back(0xFFFD);
      ++i;
    }
  }
  return out;
}

bool FileExists(const std::string& p) {
  std::ifstream f(p, std::ios::binary);
  return f.good();
}

}  // namespace

struct FontEngine::Impl {
  std::mutex mutex;
#ifdef FFCPP_HAS_FREETYPE
  FT_Library ftLib{nullptr};
  FT_Face regularFace{nullptr};
  FT_Face boldFace{nullptr};
  std::vector<uint8_t> regularMemBuf;
  std::vector<uint8_t> boldMemBuf;
#endif
};

FontEngine::FontEngine(size_t maxCachedGlyphs)
    : mImpl(new Impl()), mMaxCachedGlyphs(std::max<size_t>(64, maxCachedGlyphs)) {
#ifdef FFCPP_HAS_FREETYPE
  if (FT_Init_FreeType(&mImpl->ftLib) != 0) {
    mImpl->ftLib = nullptr;
  }
#endif
}

FontEngine::~FontEngine() {
#ifdef FFCPP_HAS_FREETYPE
  if (mImpl) {
    if (mImpl->regularFace) FT_Done_Face(mImpl->regularFace);
    if (mImpl->boldFace) FT_Done_Face(mImpl->boldFace);
    if (mImpl->ftLib) FT_Done_FreeType(mImpl->ftLib);
  }
#endif
  delete mImpl;
}

FontEngine& FontEngine::instance() {
  static FontEngine gEngine(4096);
  static std::once_flag gInitOnce;
  std::call_once(gInitOnce, []() { gEngine.loadSystemFonts(); });
  return gEngine;
}

bool FontEngine::loadSystemFonts() {
  static const char* kRegularCandidates[] = {
      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
      "/usr/share/fonts/truetype/liberation2/LiberationSans-Regular.ttf",
      "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
      "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
      "/usr/share/fonts/TTF/DejaVuSans.ttf",
      "/usr/share/fonts/dejavu/DejaVuSans.ttf",
  };
  static const char* kBoldCandidates[] = {
      "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
      "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
      "/usr/share/fonts/truetype/liberation2/LiberationSans-Bold.ttf",
      "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
      "/usr/share/fonts/truetype/freefont/FreeSansBold.ttf",
      "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
      "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf",
  };

  bool okRegular = false;
  for (const char* path : kRegularCandidates) {
    if (FileExists(path) && loadFontFromFile(path, false)) {
      okRegular = true;
      break;
    }
  }
  for (const char* path : kBoldCandidates) {
    if (FileExists(path) && loadFontFromFile(path, true)) {
      break;
    }
  }
  return okRegular;
}

bool FontEngine::loadFontFromFile(const std::string& path, bool bold) {
#ifdef FFCPP_HAS_FREETYPE
  std::lock_guard<std::mutex> lock(mImpl->mutex);
  if (!mImpl->ftLib) return false;
  FT_Face face = nullptr;
  if (FT_New_Face(mImpl->ftLib, path.c_str(), 0, &face) != 0 || !face) {
    return false;
  }
  FT_Select_Charmap(face, FT_ENCODING_UNICODE);
  if (bold) {
    if (mImpl->boldFace) FT_Done_Face(mImpl->boldFace);
    mImpl->boldFace = face;
    mImpl->boldMemBuf.clear();
    mBoldPath = path;
  } else {
    if (mImpl->regularFace) FT_Done_Face(mImpl->regularFace);
    mImpl->regularFace = face;
    mImpl->regularMemBuf.clear();
    mRegularPath = path;
  }
  mLruList.clear();
  mCacheMap.clear();
  return true;
#else
  (void)path;
  (void)bold;
  return false;
#endif
}

bool FontEngine::loadFontFromMemory(std::vector<uint8_t> ttfBytes, bool bold) {
#ifdef FFCPP_HAS_FREETYPE
  std::lock_guard<std::mutex> lock(mImpl->mutex);
  if (!mImpl->ftLib || ttfBytes.empty()) return false;
  FT_Face face = nullptr;
  auto bufCopy = std::move(ttfBytes);
  if (FT_New_Memory_Face(mImpl->ftLib, bufCopy.data(),
                         static_cast<FT_Long>(bufCopy.size()), 0, &face) != 0 ||
      !face) {
    return false;
  }
  FT_Select_Charmap(face, FT_ENCODING_UNICODE);
  if (bold) {
    if (mImpl->boldFace) FT_Done_Face(mImpl->boldFace);
    mImpl->boldFace = face;
    mImpl->boldMemBuf = std::move(bufCopy);
    mBoldPath = "<memory>";
  } else {
    if (mImpl->regularFace) FT_Done_Face(mImpl->regularFace);
    mImpl->regularFace = face;
    mImpl->regularMemBuf = std::move(bufCopy);
    mRegularPath = "<memory>";
  }
  mLruList.clear();
  mCacheMap.clear();
  return true;
#else
  (void)ttfBytes;
  (void)bold;
  return false;
#endif
}

bool FontEngine::hasFreeTypeFace() const noexcept {
#ifdef FFCPP_HAS_FREETYPE
  return mImpl && mImpl->ftLib != nullptr && mImpl->regularFace != nullptr;
#else
  return false;
#endif
}

void FontEngine::clearCache() noexcept {
  std::lock_guard<std::mutex> lock(mImpl->mutex);
  mLruList.clear();
  mCacheMap.clear();
}

const RasterizedGlyph* FontEngine::getGlyph(uint32_t codepoint, float fontSize,
                                            bool bold) {
#ifdef FFCPP_HAS_FREETYPE
  std::lock_guard<std::mutex> lock(mImpl->mutex);
  FT_Face face = (bold && mImpl->boldFace) ? mImpl->boldFace : mImpl->regularFace;
  if (!face) return nullptr;

  uint16_t pxSize = static_cast<uint16_t>(
      std::clamp(static_cast<int>(std::round(fontSize)), 6, 256));
  bool effectiveBold = (bold && mImpl->boldFace != nullptr);
  GlyphCacheKey key{codepoint, pxSize, effectiveBold};

  if (auto it = mCacheMap.find(key); it != mCacheMap.end()) {
    ++mCacheHits;
    mLruList.splice(mLruList.begin(), mLruList, it->second);
    return &it->second->second;
  }

  ++mCacheMisses;
  FT_Set_Pixel_Sizes(face, 0, pxSize);
  if (FT_Load_Char(face, static_cast<FT_ULong>(codepoint), FT_LOAD_RENDER) != 0) {
    return nullptr;
  }

  FT_GlyphSlot slot = face->glyph;
  RasterizedGlyph glyph;
  glyph.codepoint = codepoint;
  glyph.width = static_cast<int>(slot->bitmap.width);
  glyph.height = static_cast<int>(slot->bitmap.rows);
  glyph.bearingX = slot->bitmap_left;
  glyph.bearingY = slot->bitmap_top;
  glyph.advanceX = static_cast<float>(slot->advance.x) / 64.0f;

  if (glyph.width > 0 && glyph.height > 0 && slot->bitmap.buffer) {
    glyph.alphaBitmap.resize(static_cast<size_t>(glyph.width) *
                             static_cast<size_t>(glyph.height));
    int pitch = slot->bitmap.pitch;
    for (int y = 0; y < glyph.height; ++y) {
      const uint8_t* srcRow =
          (pitch >= 0) ? (slot->bitmap.buffer + y * pitch)
                       : (slot->bitmap.buffer + (glyph.height - 1 - y) * (-pitch));
      std::copy(srcRow, srcRow + glyph.width,
                glyph.alphaBitmap.data() + static_cast<size_t>(y) * glyph.width);
    }
  }

  if (mLruList.size() >= mMaxCachedGlyphs) {
    auto lastKey = mLruList.back().first;
    mCacheMap.erase(lastKey);
    mLruList.pop_back();
  }
  mLruList.emplace_front(key, std::move(glyph));
  mCacheMap[key] = mLruList.begin();
  return &mLruList.front().second;
#else
  (void)codepoint;
  (void)fontSize;
  (void)bold;
  return nullptr;
#endif
}

FontMetrics FontEngine::metrics(float fontSize, bool bold) {
  FontMetrics fm;
#ifdef FFCPP_HAS_FREETYPE
  std::lock_guard<std::mutex> lock(mImpl->mutex);
  FT_Face face = (bold && mImpl->boldFace) ? mImpl->boldFace : mImpl->regularFace;
  if (face) {
    uint16_t pxSize = static_cast<uint16_t>(
        std::clamp(static_cast<int>(std::round(fontSize)), 6, 256));
    FT_Set_Pixel_Sizes(face, 0, pxSize);
    fm.ascent = static_cast<float>(face->size->metrics.ascender) / 64.0f;
    fm.descent = static_cast<float>(-face->size->metrics.descender) / 64.0f;
    fm.lineHeight = static_cast<float>(face->size->metrics.height) / 64.0f;
    if (fm.lineHeight < fontSize) fm.lineHeight = fontSize * 1.2f;
    return fm;
  }
#else
  (void)bold;
#endif
  fm.ascent = fontSize * 0.85f;
  fm.descent = fontSize * 0.25f;
  fm.lineHeight = fontSize * 1.2f;
  return fm;
}

bool FontEngine::measureText(std::string_view utf8Text, float fontSize,
                             float fontWeight, LayoutSize& outSize) {
  if (!hasFreeTypeFace()) return false;
  bool bold = (fontWeight >= 600.0f);
  auto cps = DecodeUtf8Codepoints(utf8Text);
  float totalW = 0.0f;
  for (uint32_t cp : cps) {
    const RasterizedGlyph* g = getGlyph(cp, fontSize, bold);
    if (g) {
      totalW += g->advanceX;
    } else {
      totalW += fontSize * 0.55f;
    }
  }
  auto fm = metrics(fontSize, bold);
  outSize = {totalW, fm.lineHeight};
  return true;
}

bool FontEngine::drawText(swgl::Framebuffer& fb, const TextItem& item,
                          const std::vector<swgl::ClipRegion>& clips) {
  if (!hasFreeTypeFace()) return false;
  if (item.text.empty() || item.color.a <= 0.0f) return true;

  bool bold = (item.fontWeight >= 600.0f);
  auto fm = metrics(item.fontSize, bold);
  auto cps = DecodeUtf8Codepoints(item.text);

  float penX = item.origin.x;
  float baselineY = item.origin.y + fm.ascent;
  const float startX = penX;

  for (uint32_t cp : cps) {
    const RasterizedGlyph* g = getGlyph(cp, item.fontSize, bold);
    if (!g) {
      penX += item.fontSize * 0.55f;
      continue;
    }

    int gx0 = static_cast<int>(std::round(penX)) + g->bearingX;
    int gy0 = static_cast<int>(std::round(baselineY)) - g->bearingY;

    for (int row = 0; row < g->height; ++row) {
      int py = gy0 + row;
      if (py < 0 || py >= fb.height()) continue;
      const uint8_t* alphaRow =
          g->alphaBitmap.data() + static_cast<size_t>(row) * static_cast<size_t>(g->width);
      for (int col = 0; col < g->width; ++col) {
        uint8_t a = alphaRow[col];
        if (a == 0) continue;
        int px = gx0 + col;
        if (px < 0 || px >= fb.width()) continue;
        float cov = (static_cast<float>(a) / 255.0f) *
                    swgl::EvaluateClipCoverage(static_cast<float>(px) + 0.5f,
                                               static_cast<float>(py) + 0.5f, clips);
        if (cov > 0.0f) {
          ColorF c = item.color;
          c.a *= cov;
          fb.blendPixel(px, py, c);
        }
      }
    }
    penX += g->advanceX;
  }

  float textW = penX - startX;
  float thickness = std::max(1.0f, item.fontSize * 0.07f);
  if (item.underline && textW > 0.0f) {
    swgl::FillRect(fb, {startX, baselineY + thickness * 1.2f, textW, thickness},
                   item.color, {}, clips);
  }
  if (item.lineThrough && textW > 0.0f) {
    swgl::FillRect(fb, {startX, baselineY - fm.ascent * 0.35f, textW, thickness},
                   item.color, {}, clips);
  }
  return true;
}

}  // namespace webrender::fonts

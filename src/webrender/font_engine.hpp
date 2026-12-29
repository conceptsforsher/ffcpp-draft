/* MPL 2.0 - webrender/font_engine
 *
 * Движок шрифтов поверх FreeType2 с кэшированием глифов (архитектурный перевод
 * gfx/thebes/gfxFT2FontBase.cpp и gfx/wr/webrender/src/platform/unix/font.rs):
 *   - Инициализация FT_Library и загрузка системных TrueType/OpenType шрифтов
 *     (DejaVuSans, LiberationSans, NotoSans, FreeSans; Regular + Bold)
 *   - Поддержка загрузки шрифта из файла или буфера памяти (@font-face)
 *   - Растеризация с 8-битным сглаживанием (FT_RENDER_MODE_NORMAL) и
 *     кэш глифов GlyphCache (ключ: codepoint + pixelSize + bold)
 *   - Измерение ширины/высоты UTF-8 текста с учётом реального advance и kerning
 *   - Безопасная деградация на встроенный растровый шрифт 8x8, если FreeType
 *     отсутствует или в системе нет TTF-шрифтов
 */
#pragma once

#include <cstdint>
#include <list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "webrender/webrender_api.hpp"

namespace webrender::swgl {
class Framebuffer;
struct ClipRegion;
}

namespace webrender::fonts {

// Растеризованный глиф с 8-битной альфа-маской.
struct RasterizedGlyph {
  uint32_t codepoint{0};
  int width{0};
  int height{0};
  int bearingX{0};      // смещение слева от текущей позиции пера
  int bearingY{0};      // смещение вверх от базовой линии
  float advanceX{0.0f}; // горизонтальное продвижение пера в пикселях
  std::vector<uint8_t> alphaBitmap;  // width * height (0..255)
};

// Метрики строки текста.
struct FontMetrics {
  float ascent{0.0f};
  float descent{0.0f};
  float lineHeight{0.0f};
};

// Ключ кэша глифов.
struct GlyphCacheKey {
  uint32_t codepoint{0};
  uint16_t pixelSize{16};
  bool bold{false};

  bool operator==(const GlyphCacheKey& o) const noexcept {
    return codepoint == o.codepoint && pixelSize == o.pixelSize &&
           bold == o.bold;
  }
};

struct GlyphCacheKeyHash {
  size_t operator()(const GlyphCacheKey& k) const noexcept {
    uint64_t v = (static_cast<uint64_t>(k.codepoint) << 17) ^
                 (static_cast<uint64_t>(k.pixelSize) << 1) ^
                 (k.bold ? 1ULL : 0ULL);
    v ^= (v >> 33);
    v *= 0xff51afd7ed558ccdULL;
    v ^= (v >> 33);
    return static_cast<size_t>(v);
  }
};

// Движок FreeType2 с LRU-кэшем глифов (потокобезопасный синглтон + возможность создания локального экземпляра).
class FontEngine {
 public:
  explicit FontEngine(size_t maxCachedGlyphs = 4096);
  ~FontEngine();

  FontEngine(const FontEngine&) = delete;
  FontEngine& operator=(const FontEngine&) = delete;

  // Глобальный экземпляр с автообнаружением системных шрифтов Linux.
  static FontEngine& instance();

  // Автообнаружение и загрузка системных TTF/OTF шрифтов (DejaVu/Liberation/Noto).
  bool loadSystemFonts();

  // Явная загрузка шрифта из файла или буфера памяти (например для @font-face).
  bool loadFontFromFile(const std::string& path, bool bold = false);
  bool loadFontFromMemory(std::vector<uint8_t> ttfBytes, bool bold = false);

  bool hasFreeTypeFace() const noexcept;
  const std::string& loadedRegularPath() const noexcept { return mRegularPath; }
  const std::string& loadedBoldPath() const noexcept { return mBoldPath; }

  // Получение глифа из LRU-кэша или его растеризация через FreeType2.
  const RasterizedGlyph* getGlyph(uint32_t codepoint, float fontSize,
                                  bool bold = false);

  // Метрики шрифта для заданного размера.
  FontMetrics metrics(float fontSize, bool bold = false);

  // Измерение UTF-8 текста (true если измерено через FreeType2).
  bool measureText(std::string_view utf8Text, float fontSize, float fontWeight,
                   LayoutSize& outSize);

  // Отрисовка UTF-8 текста в SWGL Framebuffer с клиппингом и 8-битным сглаживанием.
  // Возвращает true, если отрисовка выполнена через FreeType2.
  bool drawText(swgl::Framebuffer& fb, const TextItem& item,
                const std::vector<swgl::ClipRegion>& clips);

  size_t cacheSize() const noexcept { return mCacheMap.size(); }
  uint64_t cacheHits() const noexcept { return mCacheHits; }
  uint64_t cacheMisses() const noexcept { return mCacheMisses; }
  void clearCache() noexcept;

 private:
  struct Impl;
  Impl* mImpl{nullptr};

  size_t mMaxCachedGlyphs{4096};
  std::list<std::pair<GlyphCacheKey, RasterizedGlyph>> mLruList;
  using LruIter = std::list<std::pair<GlyphCacheKey, RasterizedGlyph>>::iterator;
  std::unordered_map<GlyphCacheKey, LruIter, GlyphCacheKeyHash> mCacheMap;

  std::string mRegularPath;
  std::string mBoldPath;
  uint64_t mCacheHits{0};
  uint64_t mCacheMisses{0};
};

}  // namespace webrender::fonts

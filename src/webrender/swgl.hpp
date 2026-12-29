/* MPL 2.0 - webrender/swgl
 *
 * Программный растеризатор SWGL (архитектурный аналог gfx/wr/swgl/):
 *   - Framebuffer (RGBA8) с альфа-композитингом и CSS MixBlendMode
 *   - SDF-растеризация скруглённых прямоугольников с субпиксельным сглаживанием
 *   - рамки (solid/dashed/dotted/double), линейные и радиальные градиенты
 *   - разделимое гауссово размытие (box-shadow, filter: blur) и цветовые фильтры
 *   - встроенный масштабируемый шрифтовой растеризатор (ASCII + кириллица)
 *   - кодирование реальных PNG (zlib + CRC32) и PPM файлов
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "webrender/webrender_api.hpp"

namespace webrender::swgl {

struct ClipRegion {
  LayoutRect rect{0, 0, 0, 0};
  BorderRadius radius{};
};

class Framebuffer {
 public:
  Framebuffer(int width = 1, int height = 1);

  void resize(int width, int height);
  void clear(ColorF color = ColorF::transparent());

  int width() const noexcept { return mWidth; }
  int height() const noexcept { return mHeight; }
  uint8_t* data() noexcept { return mPixels.data(); }
  const uint8_t* data() const noexcept { return mPixels.data(); }
  const std::vector<uint8_t>& pixels() const noexcept { return mPixels; }

  ColorU getPixel(int x, int y) const noexcept;
  void setPixel(int x, int y, ColorU c) noexcept;
  void blendPixel(int x, int y, ColorF src,
                  MixBlendMode mode = MixBlendMode::Normal) noexcept;

 private:
  int mWidth;
  int mHeight;
  std::vector<uint8_t> mPixels;  // RGBA8
};

// SDF расстояние до скруглённого прямоугольника (< 0 внутри, > 0 снаружи).
float RoundedRectSdf(float px, float py, const LayoutRect& rect,
                     const BorderRadius& rad) noexcept;

// Проверка попадания в стек клипов с антиалиасингом по скруглённым углам (0..1).
float EvaluateClipCoverage(float px, float py,
                           const std::vector<ClipRegion>& clips) noexcept;

// Основные примитивы растеризации SWGL.
void FillRect(Framebuffer& fb, const LayoutRect& rect, ColorF color,
              const BorderRadius& radius, const std::vector<ClipRegion>& clips,
              MixBlendMode mode = MixBlendMode::Normal);

void DrawBorder(Framebuffer& fb, const BorderItem& border,
                const std::vector<ClipRegion>& clips);

void DrawBoxShadow(Framebuffer& fb, const BoxShadowItem& shadow,
                   const std::vector<ClipRegion>& clips);

void FillLinearGradient(Framebuffer& fb, const LinearGradientItem& grad,
                        const std::vector<ClipRegion>& clips);

void FillRadialGradient(Framebuffer& fb, const RadialGradientItem& grad,
                        const std::vector<ClipRegion>& clips);

void BlitRgba(Framebuffer& fb, const LayoutRect& dstRect,
              const uint8_t* srcRgba, int srcW, int srcH,
              const BorderRadius& radius, float opacity,
              const std::vector<ClipRegion>& clips,
              MixBlendMode mode = MixBlendMode::Normal);

// Аффинный 2D-блиттинг offscreen-слоя с матрицей CSS Transform (scale/rotate/skew/matrix).
void BlitTransformedRgba(Framebuffer& fb, const Framebuffer& src,
                         const Transform3D& transform, LayoutPoint pivot,
                         float opacity, const std::vector<ClipRegion>& clips,
                         MixBlendMode mode = MixBlendMode::Normal);

// Разделимое гауссово размытие и цветовые фильтры CSS.
void ApplyGaussianBlur(Framebuffer& fb, float sigma);
void ApplyFilterOp(Framebuffer& fb, const FilterOp& op);

// Измерение и отрисовка текста (UTF-8, ASCII + кириллица, bold/underline/strike).
LayoutSize MeasureText(std::string_view utf8Text, float fontSize,
                       float fontWeight = 400.0f);
void DrawText(Framebuffer& fb, const TextItem& item,
              const std::vector<ClipRegion>& clips);

// Экспорт буфера в PNG (настоящий zlib-сжатый PNG) и PPM (P6 binary).
std::vector<uint8_t> EncodePng(const Framebuffer& fb);
std::vector<uint8_t> EncodePpm(const Framebuffer& fb);
bool SavePng(const Framebuffer& fb, const std::string& path);
bool SavePpm(const Framebuffer& fb, const std::string& path);

}  // namespace webrender::swgl

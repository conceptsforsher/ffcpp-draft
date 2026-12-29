/* MPL 2.0 - layout/svg_renderer
 *
 * Векторный движок SVG 1.1 / 2.0 (архитектурный перевод dom/svg/ и
 * layout/svg/SVGOuterSVGFrame.cpp из Mozilla Firefox):
 *   - Поддержка viewBox, width/height, иерархии <g> и атрибутов/inline style
 *   - 2D аффинные трансформации (translate, scale, rotate, skewX, skewY, matrix)
 *   - Геометрические примитивы: <rect> (с rx/ry), <circle>, <ellipse>, <line>,
 *     <polyline>, <polygon>, <text>
 *   - Полный парсер SVG Path Data (<path d="...">): M/m, L/l, H/h, V/v,
 *     C/c, S/s, Q/q, T/t, A/a (эллиптические дуги W3C F.6.5), Z/z
 *   - Антиалиасинговый сканлайн-растеризатор с правилами nonzero / evenodd и
 *     растеризацией обводки (stroke / stroke-width)
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "dom/dom.hpp"

namespace layout::svg {

struct SvgPoint {
  float x{0.0f};
  float y{0.0f};
};

// 2D аффинная матрица [a c e; b d f; 0 0 1] (стандарт SVG matrix(a,b,c,d,e,f)).
struct SvgTransform {
  float a{1.0f}, b{0.0f}, c{0.0f}, d{1.0f}, e{0.0f}, f{0.0f};

  static SvgTransform identity() noexcept { return {}; }
  static SvgTransform translate(float tx, float ty) noexcept {
    return {1.0f, 0.0f, 0.0f, 1.0f, tx, ty};
  }
  static SvgTransform scale(float sx, float sy) noexcept {
    return {sx, 0.0f, 0.0f, sy, 0.0f, 0.0f};
  }
  static SvgTransform rotate(float deg, float cx = 0.0f, float cy = 0.0f) noexcept;
  static SvgTransform multiply(const SvgTransform& lhs, const SvgTransform& rhs) noexcept;
  SvgPoint apply(SvgPoint p) const noexcept {
    return {a * p.x + c * p.y + e, b * p.x + d * p.y + f};
  }
  float averageScale() const noexcept;
};

struct SvgPathCommand {
  char cmd{'M'};
  std::vector<float> args;
};

struct SvgSubpath {
  std::vector<SvgPoint> points;
  bool closed{false};
};

struct SvgRasterResult {
  int width{0};
  int height{0};
  std::vector<uint8_t> rgba;

  bool valid() const noexcept {
    return width > 0 && height > 0 &&
           rgba.size() == static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
  }
};

// Парсинг атрибута transform="..." (цепочка translate/scale/rotate/skewX/skewY/matrix).
SvgTransform ParseSvgTransform(std::string_view attr);

// Парсинг строки SVG Path Data (W3C SVG 1.1 §8.3).
std::vector<SvgPathCommand> ParseSvgPathData(std::string_view d);

// Тесселяция SVG Path Data в полигональные субпути (кривые Безье + дуги A/a).
std::vector<SvgSubpath> FlattenSvgPath(std::string_view d);

// Вычисление естественных размеров <svg> из атрибутов width/height и viewBox.
void ResolveSvgIntrinsicSize(const dom::Element& svgEl, float& outW, float& outH);

// Растеризация DOM-дерева <svg> в буфер RGBA8 заданного размера.
SvgRasterResult RenderSvgElement(const dom::Element& svgEl,
                                 int targetWidth = 0, int targetHeight = 0);

// Разбор и растеризация автономной SVG-разметки (например из data:image/svg+xml).
SvgRasterResult RenderSvgMarkup(std::string_view svgXml,
                                int targetWidth = 0, int targetHeight = 0);

}  // namespace layout::svg

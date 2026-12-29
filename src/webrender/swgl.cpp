/* MPL 2.0 - webrender/swgl
 *
 * Реализация программного растеризатора SWGL:
 *   - Framebuffer (RGBA8) и режимы смешивания CSS MixBlendMode
 *   - SDF-растеризация скруглённых прямоугольников
 *   - рамки, градиенты, тени с гауссовым размытием и фильтры
 *   - встроенный шрифтовой растеризатор (ASCII + кириллица)
 *   - реальный PNG-кодер (zlib + CRC32) и PPM-кодер
 */
#include "webrender/swgl.hpp"
#include "webrender/font_engine.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <unordered_map>

namespace webrender::swgl {

namespace {

inline float Clamp01(float v) noexcept {
  return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

inline uint8_t FloatToU8(float v) noexcept {
  return static_cast<uint8_t>(std::round(Clamp01(v) * 255.0f));
}

float BlendChannel(float s, float d, MixBlendMode mode) noexcept {
  switch (mode) {
    case MixBlendMode::Normal:
      return s;
    case MixBlendMode::Multiply:
      return s * d;
    case MixBlendMode::Screen:
      return s + d - s * d;
    case MixBlendMode::Overlay:
      return d < 0.5f ? (2.0f * s * d) : (1.0f - 2.0f * (1.0f - s) * (1.0f - d));
    case MixBlendMode::Darken:
      return s < d ? s : d;
    case MixBlendMode::Lighten:
      return s > d ? s : d;
    case MixBlendMode::Difference:
      return std::fabs(d - s);
  }
  return s;
}

ColorF SampleStops(const std::vector<GradientStop>& stops, float t,
                   bool repeat) noexcept {
  if (stops.empty()) return ColorF::transparent();
  if (stops.size() == 1) return stops[0].color;
  if (repeat) {
    t = t - std::floor(t);
  } else {
    t = Clamp01(t);
  }
  if (t <= stops.front().offset) return stops.front().color;
  if (t >= stops.back().offset) return stops.back().color;
  for (size_t i = 0; i + 1 < stops.size(); ++i) {
    if (t >= stops[i].offset && t <= stops[i + 1].offset) {
      float span = stops[i + 1].offset - stops[i].offset;
      float f = span > 1e-6f ? (t - stops[i].offset) / span : 0.0f;
      const auto& a = stops[i].color;
      const auto& b = stops[i + 1].color;
      return {a.r + (b.r - a.r) * f, a.g + (b.g - a.g) * f,
              a.b + (b.b - a.b) * f, a.a + (b.a - a.a) * f};
    }
  }
  return stops.back().color;
}

//-----------------------------------------------------------------------------
// Компактный встроенный битовый шрифт 8x8 (печатный ASCII 32..126 + кириллица)
//-----------------------------------------------------------------------------

using GlyphBitmap = std::array<uint8_t, 8>;

const GlyphBitmap& LookupAsciiGlyph(uint32_t cp) noexcept {
  static constexpr GlyphBitmap kBlank = {0, 0, 0, 0, 0, 0, 0, 0};
  static constexpr GlyphBitmap kFallback = {0x7E, 0x42, 0x42, 0x42,
                                            0x42, 0x42, 0x7E, 0x00};
  // Полная таблица базовых глифов ASCII 0x20..0x7E (стандартная матрица 8x8)
  static constexpr GlyphBitmap kAscii[95] = {
      {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},  // ' '
      {0x18, 0x18, 0x18, 0x18, 0x18, 0x00, 0x18, 0x00},  // '!'
      {0x6C, 0x6C, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00},  // '"'
      {0x24, 0x7E, 0x24, 0x24, 0x7E, 0x24, 0x00, 0x00},  // '#'
      {0x18, 0x3E, 0x60, 0x3C, 0x06, 0x7C, 0x18, 0x00},  // '$'
      {0x62, 0x64, 0x08, 0x10, 0x26, 0x46, 0x00, 0x00},  // '%'
      {0x38, 0x44, 0x38, 0x7A, 0x4C, 0x44, 0x3A, 0x00},  // '&'
      {0x18, 0x18, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00},  // '\''
      {0x0C, 0x18, 0x30, 0x30, 0x30, 0x18, 0x0C, 0x00},  // '('
      {0x30, 0x18, 0x0C, 0x0C, 0x0C, 0x18, 0x30, 0x00},  // ')'
      {0x00, 0x24, 0x18, 0x7E, 0x18, 0x24, 0x00, 0x00},  // '*'
      {0x00, 0x18, 0x18, 0x7E, 0x18, 0x18, 0x00, 0x00},  // '+'
      {0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x30},  // ','
      {0x00, 0x00, 0x00, 0x7E, 0x00, 0x00, 0x00, 0x00},  // '-'
      {0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00},  // '.'
      {0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x00, 0x00},  // '/'
      {0x3C, 0x66, 0x6E, 0x76, 0x66, 0x66, 0x3C, 0x00},  // '0'
      {0x18, 0x38, 0x18, 0x18, 0x18, 0x18, 0x7E, 0x00},  // '1'
      {0x3C, 0x66, 0x06, 0x1C, 0x30, 0x60, 0x7E, 0x00},  // '2'
      {0x3C, 0x66, 0x06, 0x1C, 0x06, 0x66, 0x3C, 0x00},  // '3'
      {0x0C, 0x1C, 0x3C, 0x6C, 0x7E, 0x0C, 0x0C, 0x00},  // '4'
      {0x7E, 0x60, 0x7C, 0x06, 0x06, 0x66, 0x3C, 0x00},  // '5'
      {0x3C, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x3C, 0x00},  // '6'
      {0x7E, 0x06, 0x0C, 0x18, 0x30, 0x30, 0x30, 0x00},  // '7'
      {0x3C, 0x66, 0x66, 0x3C, 0x66, 0x66, 0x3C, 0x00},  // '8'
      {0x3C, 0x66, 0x66, 0x3E, 0x06, 0x0C, 0x38, 0x00},  // '9'
      {0x00, 0x18, 0x18, 0x00, 0x18, 0x18, 0x00, 0x00},  // ':'
      {0x00, 0x18, 0x18, 0x00, 0x18, 0x18, 0x30, 0x00},  // ';'
      {0x0C, 0x18, 0x30, 0x60, 0x30, 0x18, 0x0C, 0x00},  // '<'
      {0x00, 0x00, 0x7E, 0x00, 0x7E, 0x00, 0x00, 0x00},  // '='
      {0x60, 0x30, 0x18, 0x0C, 0x18, 0x30, 0x60, 0x00},  // '>'
      {0x3C, 0x66, 0x06, 0x0C, 0x18, 0x00, 0x18, 0x00},  // '?'
      {0x3C, 0x66, 0x6E, 0x6A, 0x6E, 0x60, 0x3C, 0x00},  // '@'
      {0x18, 0x3C, 0x66, 0x66, 0x7E, 0x66, 0x66, 0x00},  // 'A'
      {0x7C, 0x66, 0x66, 0x7C, 0x66, 0x66, 0x7C, 0x00},  // 'B'
      {0x3C, 0x66, 0x60, 0x60, 0x60, 0x66, 0x3C, 0x00},  // 'C'
      {0x78, 0x6C, 0x66, 0x66, 0x66, 0x6C, 0x78, 0x00},  // 'D'
      {0x7E, 0x60, 0x60, 0x78, 0x60, 0x60, 0x7E, 0x00},  // 'E'
      {0x7E, 0x60, 0x60, 0x78, 0x60, 0x60, 0x60, 0x00},  // 'F'
      {0x3C, 0x66, 0x60, 0x6E, 0x66, 0x66, 0x3E, 0x00},  // 'G'
      {0x66, 0x66, 0x66, 0x7E, 0x66, 0x66, 0x66, 0x00},  // 'H'
      {0x3C, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00},  // 'I'
      {0x1E, 0x0C, 0x0C, 0x0C, 0x6C, 0x6C, 0x38, 0x00},  // 'J'
      {0x66, 0x6C, 0x78, 0x70, 0x78, 0x6C, 0x66, 0x00},  // 'K'
      {0x60, 0x60, 0x60, 0x60, 0x60, 0x60, 0x7E, 0x00},  // 'L'
      {0x63, 0x77, 0x7F, 0x6B, 0x63, 0x63, 0x63, 0x00},  // 'M'
      {0x66, 0x76, 0x7E, 0x7E, 0x6E, 0x66, 0x66, 0x00},  // 'N'
      {0x3C, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00},  // 'O'
      {0x7C, 0x66, 0x66, 0x7C, 0x60, 0x60, 0x60, 0x00},  // 'P'
      {0x3C, 0x66, 0x66, 0x66, 0x6A, 0x6C, 0x36, 0x00},  // 'Q'
      {0x7C, 0x66, 0x66, 0x7C, 0x6C, 0x66, 0x66, 0x00},  // 'R'
      {0x3C, 0x66, 0x60, 0x3C, 0x06, 0x66, 0x3C, 0x00},  // 'S'
      {0x7E, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00},  // 'T'
      {0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00},  // 'U'
      {0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x18, 0x00},  // 'V'
      {0x63, 0x63, 0x63, 0x6B, 0x7F, 0x77, 0x63, 0x00},  // 'W'
      {0x66, 0x66, 0x3C, 0x18, 0x3C, 0x66, 0x66, 0x00},  // 'X'
      {0x66, 0x66, 0x66, 0x3C, 0x18, 0x18, 0x18, 0x00},  // 'Y'
      {0x7E, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x7E, 0x00},  // 'Z'
      {0x3C, 0x30, 0x30, 0x30, 0x30, 0x30, 0x3C, 0x00},  // '['
      {0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x00, 0x00},  // '\\'
      {0x3C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x3C, 0x00},  // ']'
      {0x18, 0x3C, 0x66, 0x00, 0x00, 0x00, 0x00, 0x00},  // '^'
      {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7E, 0x00},  // '_'
      {0x30, 0x18, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00},  // '`'
      {0x00, 0x00, 0x3C, 0x06, 0x3E, 0x66, 0x3E, 0x00},  // 'a'
      {0x60, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x7C, 0x00},  // 'b'
      {0x00, 0x00, 0x3C, 0x66, 0x60, 0x66, 0x3C, 0x00},  // 'c'
      {0x06, 0x06, 0x3E, 0x66, 0x66, 0x66, 0x3E, 0x00},  // 'd'
      {0x00, 0x00, 0x3C, 0x66, 0x7E, 0x60, 0x3C, 0x00},  // 'e'
      {0x1C, 0x30, 0x7C, 0x30, 0x30, 0x30, 0x30, 0x00},  // 'f'
      {0x00, 0x00, 0x3E, 0x66, 0x66, 0x3E, 0x06, 0x3C},  // 'g'
      {0x60, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x66, 0x00},  // 'h'
      {0x18, 0x00, 0x38, 0x18, 0x18, 0x18, 0x3C, 0x00},  // 'i'
      {0x0C, 0x00, 0x1C, 0x0C, 0x0C, 0x0C, 0x6C, 0x38},  // 'j'
      {0x60, 0x60, 0x66, 0x6C, 0x78, 0x6C, 0x66, 0x00},  // 'k'
      {0x38, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00},  // 'l'
      {0x00, 0x00, 0x66, 0x7F, 0x7F, 0x6B, 0x63, 0x00},  // 'm'
      {0x00, 0x00, 0x7C, 0x66, 0x66, 0x66, 0x66, 0x00},  // 'n'
      {0x00, 0x00, 0x3C, 0x66, 0x66, 0x66, 0x3C, 0x00},  // 'o'
      {0x00, 0x00, 0x7C, 0x66, 0x66, 0x7C, 0x60, 0x60},  // 'p'
      {0x00, 0x00, 0x3E, 0x66, 0x66, 0x3E, 0x06, 0x06},  // 'q'
      {0x00, 0x00, 0x7C, 0x66, 0x60, 0x60, 0x60, 0x00},  // 'r'
      {0x00, 0x00, 0x3E, 0x60, 0x3C, 0x06, 0x7C, 0x00},  // 's'
      {0x30, 0x30, 0x7C, 0x30, 0x30, 0x30, 0x1C, 0x00},  // 't'
      {0x00, 0x00, 0x66, 0x66, 0x66, 0x66, 0x3E, 0x00},  // 'u'
      {0x00, 0x00, 0x66, 0x66, 0x66, 0x3C, 0x18, 0x00},  // 'v'
      {0x00, 0x00, 0x63, 0x6B, 0x7F, 0x7F, 0x36, 0x00},  // 'w'
      {0x00, 0x00, 0x66, 0x3C, 0x18, 0x3C, 0x66, 0x00},  // 'x'
      {0x00, 0x00, 0x66, 0x66, 0x66, 0x3E, 0x06, 0x3C},  // 'y'
      {0x00, 0x00, 0x7E, 0x0C, 0x18, 0x30, 0x7E, 0x00},  // 'z'
      {0x0E, 0x18, 0x18, 0x70, 0x18, 0x18, 0x0E, 0x00},  // '{'
      {0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00},  // '|'
      {0x70, 0x18, 0x18, 0x0E, 0x18, 0x18, 0x70, 0x00},  // '}'
      {0x32, 0x4C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},  // '~'
  };
  if (cp >= 0x20U && cp <= 0x7EU) return kAscii[cp - 0x20U];
  if (cp == '\t' || cp == '\n' || cp == '\r') return kBlank;
  // Базовая кириллица (омоглифы и характерные русские буквы)
  switch (cp) {
    case 0x0410: return kAscii['A' - 0x20];  // А
    case 0x0412: return kAscii['B' - 0x20];  // В
    case 0x0415: return kAscii['E' - 0x20];  // Е
    case 0x041A: return kAscii['K' - 0x20];  // К
    case 0x041C: return kAscii['M' - 0x20];  // М
    case 0x041D: return kAscii['H' - 0x20];  // Н
    case 0x041E: return kAscii['O' - 0x20];  // О
    case 0x0420: return kAscii['P' - 0x20];  // Р
    case 0x0421: return kAscii['C' - 0x20];  // С
    case 0x0422: return kAscii['T' - 0x20];  // Т
    case 0x0425: return kAscii['X' - 0x20];  // Х
    case 0x0430: return kAscii['a' - 0x20];  // а
    case 0x0435: return kAscii['e' - 0x20];  // е
    case 0x043E: return kAscii['o' - 0x20];  // о
    case 0x0440: return kAscii['p' - 0x20];  // р
    case 0x0441: return kAscii['c' - 0x20];  // с
    case 0x0443: return kAscii['y' - 0x20];  // у
    case 0x0445: return kAscii['x' - 0x20];  // х
    default: break;
  }
  return kFallback;
}

std::vector<uint32_t> DecodeUtf8(std::string_view s) {
  std::vector<uint32_t> cps;
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
      cps.push_back(c);
      ++i;
    } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
      cps.push_back(((c & 0x1FU) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3FU));
      i += 2;
    } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
      cps.push_back(((c & 0x0FU) << 12) |
                    ((static_cast<unsigned char>(s[i + 1]) & 0x3FU) << 6) |
                    (static_cast<unsigned char>(s[i + 2]) & 0x3FU));
      i += 3;
    } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
      cps.push_back(((c & 0x07U) << 18) |
                    ((static_cast<unsigned char>(s[i + 1]) & 0x3FU) << 12) |
                    ((static_cast<unsigned char>(s[i + 2]) & 0x3FU) << 6) |
                    (static_cast<unsigned char>(s[i + 3]) & 0x3FU));
      i += 4;
    } else {
      cps.push_back(0xFFFD);
      ++i;
    }
  }
  return cps;
}

void AppendBe32(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void AppendPngChunk(std::vector<uint8_t>& out, const char type[4],
                    const uint8_t* data, size_t len) {
  AppendBe32(out, static_cast<uint32_t>(len));
  size_t typeStart = out.size();
  out.insert(out.end(), type, type + 4);
  if (len > 0 && data) out.insert(out.end(), data, data + len);
  uLong crc = crc32(0L, Z_NULL, 0);
  crc = crc32(crc, out.data() + typeStart, static_cast<uInt>(len + 4));
  AppendBe32(out, static_cast<uint32_t>(crc));
}

}  // namespace

//-----------------------------------------------------------------------------
// Framebuffer
//-----------------------------------------------------------------------------

Framebuffer::Framebuffer(int width, int height)
    : mWidth(std::max(1, width)),
      mHeight(std::max(1, height)),
      mPixels(static_cast<size_t>(mWidth) * static_cast<size_t>(mHeight) * 4, 0) {}

void Framebuffer::resize(int width, int height) {
  mWidth = std::max(1, width);
  mHeight = std::max(1, height);
  mPixels.assign(static_cast<size_t>(mWidth) * static_cast<size_t>(mHeight) * 4, 0);
}

void Framebuffer::clear(ColorF color) {
  ColorU u{FloatToU8(color.r), FloatToU8(color.g), FloatToU8(color.b),
           FloatToU8(color.a)};
  for (size_t i = 0; i < mPixels.size(); i += 4) {
    mPixels[i] = u.r;
    mPixels[i + 1] = u.g;
    mPixels[i + 2] = u.b;
    mPixels[i + 3] = u.a;
  }
}

ColorU Framebuffer::getPixel(int x, int y) const noexcept {
  if (x < 0 || y < 0 || x >= mWidth || y >= mHeight) return {0, 0, 0, 0};
  size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(mWidth) +
                static_cast<size_t>(x)) * 4;
  return {mPixels[idx], mPixels[idx + 1], mPixels[idx + 2], mPixels[idx + 3]};
}

void Framebuffer::setPixel(int x, int y, ColorU c) noexcept {
  if (x < 0 || y < 0 || x >= mWidth || y >= mHeight) return;
  size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(mWidth) +
                static_cast<size_t>(x)) * 4;
  mPixels[idx] = c.r;
  mPixels[idx + 1] = c.g;
  mPixels[idx + 2] = c.b;
  mPixels[idx + 3] = c.a;
}

void Framebuffer::blendPixel(int x, int y, ColorF src,
                             MixBlendMode mode) noexcept {
  if (x < 0 || y < 0 || x >= mWidth || y >= mHeight || src.a <= 0.0f) return;
  size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(mWidth) +
                static_cast<size_t>(x)) * 4;
  float sa = Clamp01(src.a);
  if (sa >= 0.999f && mode == MixBlendMode::Normal) {
    mPixels[idx] = FloatToU8(src.r);
    mPixels[idx + 1] = FloatToU8(src.g);
    mPixels[idx + 2] = FloatToU8(src.b);
    mPixels[idx + 3] = 255;
    return;
  }
  float dr = mPixels[idx] / 255.0f;
  float dg = mPixels[idx + 1] / 255.0f;
  float db = mPixels[idx + 2] / 255.0f;
  float da = mPixels[idx + 3] / 255.0f;

  float br = BlendChannel(Clamp01(src.r), dr, mode);
  float bg = BlendChannel(Clamp01(src.g), dg, mode);
  float bb = BlendChannel(Clamp01(src.b), db, mode);

  float sr = (1.0f - da) * Clamp01(src.r) + da * br;
  float sg = (1.0f - da) * Clamp01(src.g) + da * bg;
  float sb = (1.0f - da) * Clamp01(src.b) + da * bb;

  float outA = sa + da * (1.0f - sa);
  if (outA <= 1e-6f) return;
  float outR = (sr * sa + dr * da * (1.0f - sa)) / outA;
  float outG = (sg * sa + dg * da * (1.0f - sa)) / outA;
  float outB = (sb * sa + db * da * (1.0f - sa)) / outA;

  mPixels[idx] = FloatToU8(outR);
  mPixels[idx + 1] = FloatToU8(outG);
  mPixels[idx + 2] = FloatToU8(outB);
  mPixels[idx + 3] = FloatToU8(outA);
}

//-----------------------------------------------------------------------------
// SDF-геометрия и клипы
//-----------------------------------------------------------------------------

float RoundedRectSdf(float px, float py, const LayoutRect& rect,
                     const BorderRadius& rad) noexcept {
  float cx = rect.x + rect.width * 0.5f;
  float cy = rect.y + rect.height * 0.5f;
  float hx = rect.width * 0.5f;
  float hy = rect.height * 0.5f;
  float dx = px - cx;
  float dy = py - cy;

  float r = 0.0f;
  if (dx >= 0.0f) {
    r = (dy < 0.0f) ? rad.topRight : rad.bottomRight;
  } else {
    r = (dy < 0.0f) ? rad.topLeft : rad.bottomLeft;
  }
  r = std::min(r, std::min(hx, hy));

  float qx = std::fabs(dx) - (hx - r);
  float qy = std::fabs(dy) - (hy - r);
  float outDist = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f));
  float inDist = std::min(std::max(qx, qy), 0.0f);
  return outDist + inDist - r;
}

float EvaluateClipCoverage(float px, float py,
                           const std::vector<ClipRegion>& clips) noexcept {
  float cov = 1.0f;
  for (const auto& c : clips) {
    if (c.radius.isZero()) {
      if (px < c.rect.x || px >= c.rect.right() ||
          py < c.rect.y || py >= c.rect.bottom()) {
        return 0.0f;
      }
    } else {
      float d = RoundedRectSdf(px, py, c.rect, c.radius);
      float a = Clamp01(0.5f - d);
      cov *= a;
      if (cov <= 0.001f) return 0.0f;
    }
  }
  return cov;
}

//-----------------------------------------------------------------------------
// Растеризация прямоугольников, рамок, теней, градиентов, изображений
//-----------------------------------------------------------------------------

void FillRect(Framebuffer& fb, const LayoutRect& rect, ColorF color,
              const BorderRadius& radius, const std::vector<ClipRegion>& clips,
              MixBlendMode mode) {
  if (rect.isEmpty() || color.a <= 0.0f) return;
  LayoutRect bounds = rect;
  for (const auto& c : clips) bounds = bounds.intersect(c.rect);
  if (bounds.isEmpty()) return;

  int x0 = std::max(0, static_cast<int>(std::floor(bounds.x)));
  int y0 = std::max(0, static_cast<int>(std::floor(bounds.y)));
  int x1 = std::min(fb.width(), static_cast<int>(std::ceil(bounds.right())));
  int y1 = std::min(fb.height(), static_cast<int>(std::ceil(bounds.bottom())));

  bool fastRect = radius.isZero();
  for (int y = y0; y < y1; ++y) {
    float py = y + 0.5f;
    for (int x = x0; x < x1; ++x) {
      float px = x + 0.5f;
      float cov = EvaluateClipCoverage(px, py, clips);
      if (cov <= 0.001f) continue;
      if (!fastRect) {
        float sdf = RoundedRectSdf(px, py, rect, radius);
        cov *= Clamp01(0.5f - sdf);
        if (cov <= 0.001f) continue;
      }
      ColorF c = color;
      c.a *= cov;
      fb.blendPixel(x, y, c, mode);
    }
  }
}

void DrawBorder(Framebuffer& fb, const BorderItem& border,
                const std::vector<ClipRegion>& clips) {
  const auto& r = border.bounds;
  if (r.isEmpty()) return;

  auto drawSide = [&](const BorderSideSpec& side, LayoutRect strip,
                      bool horizontal) {
    if (side.width <= 0.0f || side.style == BorderStyle::None || side.color.a <= 0.0f) {
      return;
    }
    if (side.style == BorderStyle::Solid || side.style == BorderStyle::Double) {
      if (side.style == BorderStyle::Double && side.width >= 3.0f) {
        float w = side.width / 3.0f;
        if (horizontal) {
          FillRect(fb, {strip.x, strip.y, strip.width, w}, side.color, {}, clips);
          FillRect(fb, {strip.x, strip.bottom() - w, strip.width, w}, side.color, {}, clips);
        } else {
          FillRect(fb, {strip.x, strip.y, w, strip.height}, side.color, {}, clips);
          FillRect(fb, {strip.right() - w, strip.y, w, strip.height}, side.color, {}, clips);
        }
      } else {
        FillRect(fb, strip, side.color, {}, clips);
      }
      return;
    }
    // Dashed / Dotted
    float seg = (side.style == BorderStyle::Dotted) ? side.width : side.width * 3.0f;
    float gap = seg;
    if (horizontal) {
      for (float x = strip.x; x < strip.right(); x += seg + gap) {
        float w = std::min(seg, strip.right() - x);
        FillRect(fb, {x, strip.y, w, strip.height}, side.color, {}, clips);
      }
    } else {
      for (float y = strip.y; y < strip.bottom(); y += seg + gap) {
        float h = std::min(seg, strip.bottom() - y);
        FillRect(fb, {strip.x, y, strip.width, h}, side.color, {}, clips);
      }
    }
  };

  // Если есть скругление и одинаковый цвет solid — рисуем по разности двух SDF!
  if (!border.radius.isZero() && border.top.style == BorderStyle::Solid &&
      border.top.width > 0.0f && border.top.width == border.left.width) {
    float bw = border.top.width;
    LayoutRect inner{r.x + bw, r.y + bw, std::max(0.0f, r.width - 2.0f * bw),
                     std::max(0.0f, r.height - 2.0f * bw)};
    BorderRadius inRad{
        std::max(0.0f, border.radius.topLeft - bw),
        std::max(0.0f, border.radius.topRight - bw),
        std::max(0.0f, border.radius.bottomRight - bw),
        std::max(0.0f, border.radius.bottomLeft - bw),
    };
    int x0 = std::max(0, static_cast<int>(std::floor(r.x)));
    int y0 = std::max(0, static_cast<int>(std::floor(r.y)));
    int x1 = std::min(fb.width(), static_cast<int>(std::ceil(r.right())));
    int y1 = std::min(fb.height(), static_cast<int>(std::ceil(r.bottom())));
    for (int y = y0; y < y1; ++y) {
      for (int x = x0; x < x1; ++x) {
        float px = x + 0.5f, py = y + 0.5f;
        float outCov = Clamp01(0.5f - RoundedRectSdf(px, py, r, border.radius));
        float inCov = Clamp01(0.5f - RoundedRectSdf(px, py, inner, inRad));
        float ring = Clamp01(outCov - inCov) * EvaluateClipCoverage(px, py, clips);
        if (ring > 0.001f) {
          ColorF c = border.top.color;
          c.a *= ring;
          fb.blendPixel(x, y, c);
        }
      }
    }
    return;
  }

  drawSide(border.top, {r.x, r.y, r.width, border.top.width}, true);
  drawSide(border.bottom, {r.x, r.bottom() - border.bottom.width, r.width, border.bottom.width}, true);
  drawSide(border.left, {r.x, r.y, border.left.width, r.height}, false);
  drawSide(border.right, {r.right() - border.right.width, r.y, border.right.width, r.height}, false);
}

void DrawBoxShadow(Framebuffer& fb, const BoxShadowItem& shadow,
                   const std::vector<ClipRegion>& clips) {
  if (shadow.color.a <= 0.0f || shadow.boxBounds.isEmpty()) return;
  float pad = std::ceil(shadow.blurRadius * 2.5f) + std::fabs(shadow.spreadRadius) + 2.0f;
  LayoutRect expanded{
      shadow.boxBounds.x + shadow.offset.x - shadow.spreadRadius,
      shadow.boxBounds.y + shadow.offset.y - shadow.spreadRadius,
      std::max(0.0f, shadow.boxBounds.width + 2.0f * shadow.spreadRadius),
      std::max(0.0f, shadow.boxBounds.height + 2.0f * shadow.spreadRadius),
  };

  LayoutRect offBounds{
      std::floor(expanded.x - pad),
      std::floor(expanded.y - pad),
      std::ceil(expanded.width + 2.0f * pad),
      std::ceil(expanded.height + 2.0f * pad),
  };
  int offW = std::clamp(static_cast<int>(offBounds.width), 1, fb.width() + 256);
  int offH = std::clamp(static_cast<int>(offBounds.height), 1, fb.height() + 256);
  Framebuffer tmp(offW, offH);
  LayoutRect localRect{expanded.x - offBounds.x, expanded.y - offBounds.y,
                       expanded.width, expanded.height};
  FillRect(tmp, localRect, shadow.color, shadow.borderRadius, {});
  if (shadow.blurRadius > 0.25f) {
    ApplyGaussianBlur(tmp, shadow.blurRadius * 0.5f);
  }

  int x0 = std::max(0, static_cast<int>(offBounds.x));
  int y0 = std::max(0, static_cast<int>(offBounds.y));
  int x1 = std::min(fb.width(), static_cast<int>(offBounds.x) + offW);
  int y1 = std::min(fb.height(), static_cast<int>(offBounds.y) + offH);
  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      float px = x + 0.5f, py = y + 0.5f;
      if (!shadow.inset) {
        // Внешняя тень не рисуется поверх самого непрозрачного бокса (если есть вырез)
        float inside = RoundedRectSdf(px, py, shadow.boxBounds, shadow.borderRadius);
        if (inside < -0.5f) continue;
      } else {
        float inside = RoundedRectSdf(px, py, shadow.boxBounds, shadow.borderRadius);
        if (inside > 0.5f) continue;
      }
      float cov = EvaluateClipCoverage(px, py, clips);
      if (cov <= 0.001f) continue;
      ColorU s = tmp.getPixel(x - static_cast<int>(offBounds.x),
                              y - static_cast<int>(offBounds.y));
      if (s.a == 0) continue;
      fb.blendPixel(x, y,
                    {s.r / 255.0f, s.g / 255.0f, s.b / 255.0f,
                     (s.a / 255.0f) * cov});
    }
  }
}

void FillLinearGradient(Framebuffer& fb, const LinearGradientItem& grad,
                        const std::vector<ClipRegion>& clips) {
  if (grad.bounds.isEmpty() || grad.stops.empty()) return;
  float vx = grad.endPoint.x - grad.startPoint.x;
  float vy = grad.endPoint.y - grad.startPoint.y;
  float len2 = vx * vx + vy * vy;
  if (len2 <= 1e-6f) return;

  int x0 = std::max(0, static_cast<int>(std::floor(grad.bounds.x)));
  int y0 = std::max(0, static_cast<int>(std::floor(grad.bounds.y)));
  int x1 = std::min(fb.width(), static_cast<int>(std::ceil(grad.bounds.right())));
  int y1 = std::min(fb.height(), static_cast<int>(std::ceil(grad.bounds.bottom())));

  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      float px = x + 0.5f, py = y + 0.5f;
      float cov = EvaluateClipCoverage(px, py, clips);
      if (cov <= 0.001f) continue;
      if (!grad.radius.isZero()) {
        cov *= Clamp01(0.5f - RoundedRectSdf(px, py, grad.bounds, grad.radius));
        if (cov <= 0.001f) continue;
      }
      float lx = px - grad.bounds.x - grad.startPoint.x;
      float ly = py - grad.bounds.y - grad.startPoint.y;
      float t = (lx * vx + ly * vy) / len2;
      ColorF c = SampleStops(grad.stops, t, grad.repeat);
      c.a *= cov;
      fb.blendPixel(x, y, c);
    }
  }
}

void FillRadialGradient(Framebuffer& fb, const RadialGradientItem& grad,
                        const std::vector<ClipRegion>& clips) {
  if (grad.bounds.isEmpty() || grad.stops.empty()) return;
  float rx = std::max(1e-3f, grad.radiusXY.width);
  float ry = std::max(1e-3f, grad.radiusXY.height);

  int x0 = std::max(0, static_cast<int>(std::floor(grad.bounds.x)));
  int y0 = std::max(0, static_cast<int>(std::floor(grad.bounds.y)));
  int x1 = std::min(fb.width(), static_cast<int>(std::ceil(grad.bounds.right())));
  int y1 = std::min(fb.height(), static_cast<int>(std::ceil(grad.bounds.bottom())));

  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      float px = x + 0.5f, py = y + 0.5f;
      float cov = EvaluateClipCoverage(px, py, clips);
      if (cov <= 0.001f) continue;
      if (!grad.borderRadius.isZero()) {
        cov *= Clamp01(0.5f - RoundedRectSdf(px, py, grad.bounds, grad.borderRadius));
        if (cov <= 0.001f) continue;
      }
      float dx = (px - grad.bounds.x - grad.center.x) / rx;
      float dy = (py - grad.bounds.y - grad.center.y) / ry;
      float t = std::hypot(dx, dy);
      ColorF c = SampleStops(grad.stops, t, false);
      c.a *= cov;
      fb.blendPixel(x, y, c);
    }
  }
}

void BlitRgba(Framebuffer& fb, const LayoutRect& dstRect,
              const uint8_t* srcRgba, int srcW, int srcH,
              const BorderRadius& radius, float opacity,
              const std::vector<ClipRegion>& clips, MixBlendMode mode) {
  if (!srcRgba || srcW <= 0 || srcH <= 0 || dstRect.isEmpty() || opacity <= 0.0f) {
    return;
  }
  int x0 = std::max(0, static_cast<int>(std::floor(dstRect.x)));
  int y0 = std::max(0, static_cast<int>(std::floor(dstRect.y)));
  int x1 = std::min(fb.width(), static_cast<int>(std::ceil(dstRect.right())));
  int y1 = std::min(fb.height(), static_cast<int>(std::ceil(dstRect.bottom())));

  for (int y = y0; y < y1; ++y) {
    float v = ((y + 0.5f) - dstRect.y) / dstRect.height;
    int sy = std::clamp(static_cast<int>(v * srcH), 0, srcH - 1);
    for (int x = x0; x < x1; ++x) {
      float px = x + 0.5f, py = y + 0.5f;
      float cov = EvaluateClipCoverage(px, py, clips);
      if (cov <= 0.001f) continue;
      if (!radius.isZero()) {
        cov *= Clamp01(0.5f - RoundedRectSdf(px, py, dstRect, radius));
        if (cov <= 0.001f) continue;
      }
      float u = (px - dstRect.x) / dstRect.width;
      int sx = std::clamp(static_cast<int>(u * srcW), 0, srcW - 1);
      size_t idx = (static_cast<size_t>(sy) * static_cast<size_t>(srcW) +
                    static_cast<size_t>(sx)) * 4;
      ColorF c{srcRgba[idx] / 255.0f, srcRgba[idx + 1] / 255.0f,
               srcRgba[idx + 2] / 255.0f,
               (srcRgba[idx + 3] / 255.0f) * opacity * cov};
      fb.blendPixel(x, y, c, mode);
    }
  }
}

void BlitTransformedRgba(Framebuffer& fb, const Framebuffer& src,
                         const Transform4F& transform, LayoutPoint pivot,
                         float opacity, const std::vector<ClipRegion>& clips,
                         MixBlendMode mode) {
  if (opacity <= 0.0f || src.width() <= 0 || src.height() <= 0) return;

  const float a = transform.m[0];
  const float c = transform.m[1];
  const float tx = transform.m[3];
  const float b = transform.m[4];
  const float d = transform.m[5];
  const float ty = transform.m[7];

  const float det = a * d - b * c;
  if (std::fabs(det) < 1e-6f) return;
  const float invDet = 1.0f / det;

  const int dstW = fb.width();
  const int dstH = fb.height();
  const int srcW = src.width();
  const int srcH = src.height();
  const uint8_t* srcData = src.data();

  auto sampleBilinear = [&](float sx, float sy) -> ColorF {
    // Преобразуем в координаты центров пикселей [0 .. srcW-1]
    float fx = sx - 0.5f;
    float fy = sy - 0.5f;
    if (fx < -0.5f || fy < -0.5f || fx > static_cast<float>(srcW) - 0.5f ||
        fy > static_cast<float>(srcH) - 0.5f) {
      return ColorF::transparent();
    }
    int x0 = static_cast<int>(std::floor(fx));
    int y0 = static_cast<int>(std::floor(fy));
    float txFrac = fx - static_cast<float>(x0);
    float tyFrac = fy - static_cast<float>(y0);
    int x1 = std::clamp(x0 + 1, 0, srcW - 1);
    int y1 = std::clamp(y0 + 1, 0, srcH - 1);
    x0 = std::clamp(x0, 0, srcW - 1);
    y0 = std::clamp(y0, 0, srcH - 1);

    auto fetch = [&](int x, int y) -> ColorF {
      size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(srcW) +
                    static_cast<size_t>(x)) * 4;
      return {srcData[idx] / 255.0f, srcData[idx + 1] / 255.0f,
              srcData[idx + 2] / 255.0f, srcData[idx + 3] / 255.0f};
    };
    ColorF c00 = fetch(x0, y0);
    ColorF c10 = fetch(x1, y0);
    ColorF c01 = fetch(x0, y1);
    ColorF c11 = fetch(x1, y1);

    float w00 = (1.0f - txFrac) * (1.0f - tyFrac);
    float w10 = txFrac * (1.0f - tyFrac);
    float w01 = (1.0f - txFrac) * tyFrac;
    float w11 = txFrac * tyFrac;

    // Предумноженная билинейная интерполяция для чистых краёв
    float outA = c00.a * w00 + c10.a * w10 + c01.a * w01 + c11.a * w11;
    if (outA <= 1e-4f) return ColorF::transparent();
    float outR = (c00.r * c00.a * w00 + c10.r * c10.a * w10 +
                  c01.r * c01.a * w01 + c11.r * c11.a * w11) / outA;
    float outG = (c00.g * c00.a * w00 + c10.g * c10.a * w10 +
                  c01.g * c01.a * w01 + c11.g * c11.a * w11) / outA;
    float outB = (c00.b * c00.a * w00 + c10.b * c10.a * w10 +
                  c01.b * c01.a * w01 + c11.b * c11.a * w11) / outA;
    return {outR, outG, outB, outA};
  };

  for (int y = 0; y < dstH; ++y) {
    float py = static_cast<float>(y) + 0.5f;
    float ry = py - pivot.y - ty;
    for (int x = 0; x < dstW; ++x) {
      float px = static_cast<float>(x) + 0.5f;
      float rx = px - pivot.x - tx;
      float sx = pivot.x + (d * rx - c * ry) * invDet;
      float sy = pivot.y + (-b * rx + a * ry) * invDet;
      if (sx < 0.0f || sy < 0.0f || sx >= static_cast<float>(srcW) ||
          sy >= static_cast<float>(srcH)) {
        continue;
      }
      ColorF sampled = sampleBilinear(sx, sy);
      if (sampled.a <= 1e-4f) continue;
      float cov = EvaluateClipCoverage(px, py, clips);
      if (cov <= 0.001f) continue;
      sampled.a *= opacity * cov;
      fb.blendPixel(x, y, sampled, mode);
    }
  }
}

//-----------------------------------------------------------------------------
// Разделимое гауссово размытие и цветовые фильтры
//-----------------------------------------------------------------------------

void ApplyGaussianBlur(Framebuffer& fb, float sigma) {
  if (sigma < 0.25f) return;
  int radius = std::clamp(static_cast<int>(std::ceil(sigma * 3.0f)), 1, 32);
  std::vector<float> kernel(static_cast<size_t>(2 * radius + 1));
  float sum = 0.0f;
  float inv2s2 = 1.0f / (2.0f * sigma * sigma);
  for (int i = -radius; i <= radius; ++i) {
    float w = std::exp(-static_cast<float>(i * i) * inv2s2);
    kernel[static_cast<size_t>(i + radius)] = w;
    sum += w;
  }
  for (float& w : kernel) w /= sum;

  const int w = fb.width();
  const int h = fb.height();
  std::vector<uint8_t> horiz(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0);

  // Горизонтальный проход
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      float acc[4] = {0, 0, 0, 0};
      for (int k = -radius; k <= radius; ++k) {
        int sx = std::clamp(x + k, 0, w - 1);
        ColorU p = fb.getPixel(sx, y);
        float kw = kernel[static_cast<size_t>(k + radius)];
        acc[0] += p.r * kw;
        acc[1] += p.g * kw;
        acc[2] += p.b * kw;
        acc[3] += p.a * kw;
      }
      size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(w) +
                    static_cast<size_t>(x)) * 4;
      for (int c = 0; c < 4; ++c) {
        horiz[idx + static_cast<size_t>(c)] =
            static_cast<uint8_t>(std::clamp(std::round(acc[c]), 0.0f, 255.0f));
      }
    }
  }

  // Вертикальный проход
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      float acc[4] = {0, 0, 0, 0};
      for (int k = -radius; k <= radius; ++k) {
        int sy = std::clamp(y + k, 0, h - 1);
        size_t sidx = (static_cast<size_t>(sy) * static_cast<size_t>(w) +
                       static_cast<size_t>(x)) * 4;
        float kw = kernel[static_cast<size_t>(k + radius)];
        for (int c = 0; c < 4; ++c) {
          acc[c] += horiz[sidx + static_cast<size_t>(c)] * kw;
        }
      }
      fb.setPixel(x, y, {
          static_cast<uint8_t>(std::clamp(std::round(acc[0]), 0.0f, 255.0f)),
          static_cast<uint8_t>(std::clamp(std::round(acc[1]), 0.0f, 255.0f)),
          static_cast<uint8_t>(std::clamp(std::round(acc[2]), 0.0f, 255.0f)),
          static_cast<uint8_t>(std::clamp(std::round(acc[3]), 0.0f, 255.0f)),
      });
    }
  }
}

void ApplyFilterOp(Framebuffer& fb, const FilterOp& op) {
  if (op.kind == FilterKind::Blur) {
    ApplyGaussianBlur(fb, op.amount);
    return;
  }
  uint8_t* px = fb.data();
  size_t total = static_cast<size_t>(fb.width()) * static_cast<size_t>(fb.height()) * 4;
  for (size_t i = 0; i < total; i += 4) {
    float r = px[i] / 255.0f;
    float g = px[i + 1] / 255.0f;
    float b = px[i + 2] / 255.0f;
    float a = px[i + 3] / 255.0f;
    switch (op.kind) {
      case FilterKind::Brightness:
        r *= op.amount;
        g *= op.amount;
        b *= op.amount;
        break;
      case FilterKind::Contrast:
        r = (r - 0.5f) * op.amount + 0.5f;
        g = (g - 0.5f) * op.amount + 0.5f;
        b = (b - 0.5f) * op.amount + 0.5f;
        break;
      case FilterKind::Grayscale: {
        float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        float amt = Clamp01(op.amount);
        r = r + (lum - r) * amt;
        g = g + (lum - g) * amt;
        b = b + (lum - b) * amt;
        break;
      }
      case FilterKind::Invert: {
        float amt = Clamp01(op.amount);
        r = r + ((1.0f - r) - r) * amt;
        g = g + ((1.0f - g) - g) * amt;
        b = b + ((1.0f - b) - b) * amt;
        break;
      }
      case FilterKind::Sepia: {
        float amt = Clamp01(op.amount);
        float sr = Clamp01(0.393f * r + 0.769f * g + 0.189f * b);
        float sg = Clamp01(0.349f * r + 0.686f * g + 0.168f * b);
        float sb = Clamp01(0.272f * r + 0.534f * g + 0.131f * b);
        r = r + (sr - r) * amt;
        g = g + (sg - g) * amt;
        b = b + (sb - b) * amt;
        break;
      }
      case FilterKind::Opacity:
        a *= Clamp01(op.amount);
        break;
      case FilterKind::Blur:
        break;
    }
    px[i] = FloatToU8(r);
    px[i + 1] = FloatToU8(g);
    px[i + 2] = FloatToU8(b);
    px[i + 3] = FloatToU8(a);
  }
}

//-----------------------------------------------------------------------------
// Текст (измерение и растеризация)
//-----------------------------------------------------------------------------

LayoutSize MeasureText(std::string_view utf8Text, float fontSize,
                       float fontWeight) {
  LayoutSize ftSize;
  if (fonts::FontEngine::instance().measureText(utf8Text, fontSize, fontWeight,
                                                ftSize)) {
    return ftSize;
  }
  auto cps = DecodeUtf8(utf8Text);
  float scale = std::max(0.5f, fontSize / 10.0f);
  float advance = 8.0f * scale * (fontWeight >= 600.0f ? 1.05f : 1.0f);
  return {static_cast<float>(cps.size()) * advance, fontSize * 1.2f};
}

void DrawText(Framebuffer& fb, const TextItem& item,
              const std::vector<ClipRegion>& clips) {
  if (item.text.empty() || item.color.a <= 0.0f) return;
  if (fonts::FontEngine::instance().drawText(fb, item, clips)) {
    return;
  }
  auto cps = DecodeUtf8(item.text);
  float scale = std::max(0.5f, item.fontSize / 10.0f);
  bool bold = (item.fontWeight >= 600.0f);
  float advance = 8.0f * scale * (bold ? 1.05f : 1.0f);
  float penX = item.origin.x;
  float penY = item.origin.y + item.fontSize * 0.15f;

  int pixW = std::max(1, static_cast<int>(std::ceil(scale)));
  int pixH = std::max(1, static_cast<int>(std::ceil(scale)));

  for (uint32_t cp : cps) {
    const auto& bmp = LookupAsciiGlyph(cp);
    for (int row = 0; row < 8; ++row) {
      uint8_t bits = bmp[static_cast<size_t>(row)];
      if (bits == 0) continue;
      for (int col = 0; col < 8; ++col) {
        if ((bits & (0x80U >> col)) == 0) continue;
        int gx = static_cast<int>(std::round(penX + col * scale));
        int gy = static_cast<int>(std::round(penY + row * scale));
        int w = bold ? pixW + 1 : pixW;
        for (int dy = 0; dy < pixH; ++dy) {
          for (int dx = 0; dx < w; ++dx) {
            int px = gx + dx;
            int py = gy + dy;
            float cov = EvaluateClipCoverage(px + 0.5f, py + 0.5f, clips);
            if (cov > 0.001f) {
              ColorF c = item.color;
              c.a *= cov;
              fb.blendPixel(px, py, c);
            }
          }
        }
      }
    }
    penX += advance;
  }

  float totalW = penX - item.origin.x;
  if (item.underline) {
    FillRect(fb, {item.origin.x, penY + 8.5f * scale, totalW, std::max(1.0f, scale * 0.8f)},
             item.color, {}, clips);
  }
  if (item.lineThrough) {
    FillRect(fb, {item.origin.x, penY + 4.0f * scale, totalW, std::max(1.0f, scale * 0.8f)},
             item.color, {}, clips);
  }
}

//-----------------------------------------------------------------------------
// Реальный PNG (zlib + CRC32) и PPM экспорт
//-----------------------------------------------------------------------------

std::vector<uint8_t> EncodePng(const Framebuffer& fb) {
  std::vector<uint8_t> png;
  static constexpr uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
  png.insert(png.end(), kSig, kSig + 8);

  // IHDR: 13 байт (width, height, bitDepth=8, colorType=6 RGBA, comp=0, filt=0, interlace=0)
  std::vector<uint8_t> ihdr;
  AppendBe32(ihdr, static_cast<uint32_t>(fb.width()));
  AppendBe32(ihdr, static_cast<uint32_t>(fb.height()));
  ihdr.push_back(8);  // 8 бит на канал
  ihdr.push_back(6);  // Truecolor + Alpha (RGBA)
  ihdr.push_back(0);
  ihdr.push_back(0);
  ihdr.push_back(0);
  AppendPngChunk(png, "IHDR", ihdr.data(), ihdr.size());

  // Сырые сканлайны с фильтром 0 (None)
  const size_t rowBytes = static_cast<size_t>(fb.width()) * 4;
  std::vector<uint8_t> raw;
  raw.reserve(static_cast<size_t>(fb.height()) * (rowBytes + 1));
  for (int y = 0; y < fb.height(); ++y) {
    raw.push_back(0);
    const uint8_t* rowPtr = fb.data() + static_cast<size_t>(y) * rowBytes;
    raw.insert(raw.end(), rowPtr, rowPtr + rowBytes);
  }

  // Сжатие zlib (IDAT)
  uLongf compBound = compressBound(static_cast<uLong>(raw.size()));
  std::vector<uint8_t> comp(compBound);
  if (compress2(comp.data(), &compBound, raw.data(),
                static_cast<uLong>(raw.size()), Z_BEST_SPEED) == Z_OK) {
    comp.resize(compBound);
    AppendPngChunk(png, "IDAT", comp.data(), comp.size());
  }

  AppendPngChunk(png, "IEND", nullptr, 0);
  return png;
}

bool SavePng(const Framebuffer& fb, const std::string& path) {
  auto bytes = EncodePng(fb);
  std::ofstream ofs(path, std::ios::binary);
  if (!ofs) return false;
  ofs.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  return ofs.good();
}

std::vector<uint8_t> EncodePpm(const Framebuffer& fb) {
  std::string hdr =
      "P6\n" + std::to_string(fb.width()) + " " + std::to_string(fb.height()) + "\n255\n";
  size_t count = static_cast<size_t>(fb.width()) * static_cast<size_t>(fb.height());
  std::vector<uint8_t> out;
  out.reserve(hdr.size() + count * 3);
  out.insert(out.end(), hdr.begin(), hdr.end());
  const uint8_t* p = fb.data();
  for (size_t i = 0; i < count; ++i) {
    out.push_back(p[i * 4 + 0]);
    out.push_back(p[i * 4 + 1]);
    out.push_back(p[i * 4 + 2]);
  }
  return out;
}

bool SavePpm(const Framebuffer& fb, const std::string& path) {
  auto bytes = EncodePpm(fb);
  std::ofstream ofs(path, std::ios::binary);
  if (!ofs) return false;
  ofs.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  return ofs.good();
}

}  // namespace webrender::swgl

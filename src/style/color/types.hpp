/* MPL 2.0 - style/color
 *
 * Типы цветов CSS Color Level 4 (перевод servo/components/style/color/).
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace style::color {

struct ColorComponents {
  float c0{0.0f};
  float c1{0.0f};
  float c2{0.0f};

  constexpr ColorComponents() = default;
  constexpr ColorComponents(float a, float b, float c) noexcept
      : c0(a), c1(b), c2(c) {}

  constexpr ColorComponents operator+(const ColorComponents& o) const noexcept {
    return {c0 + o.c0, c1 + o.c1, c2 + o.c2};
  }
  constexpr ColorComponents operator-(const ColorComponents& o) const noexcept {
    return {c0 - o.c0, c1 - o.c1, c2 - o.c2};
  }
  constexpr ColorComponents operator*(const ColorComponents& o) const noexcept {
    return {c0 * o.c0, c1 * o.c1, c2 * o.c2};
  }
  constexpr ColorComponents operator*(float s) const noexcept {
    return {c0 * s, c1 * s, c2 * s};
  }
};

enum class ColorSpace : uint8_t {
  Srgb = 0,
  SrgbLinear,
  Hsl,
  Hwb,
  Lab,
  Lch,
  Oklab,
  Oklch,
  XyzD65,
  XyzD50,
};

struct RGBAColor {
  float red{0.0f};
  float green{0.0f};
  float blue{0.0f};
  float alpha{1.0f};

  constexpr RGBAColor() = default;
  constexpr RGBAColor(float r, float g, float b, float a = 1.0f) noexcept
      : red(r), green(g), blue(b), alpha(a) {}

  static constexpr RGBAColor from_u8(uint8_t r, uint8_t g, uint8_t b,
                                     uint8_t a = 255) noexcept {
    return {r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
  }

  static constexpr RGBAColor red_color() noexcept { return {1.0f, 0.0f, 0.0f, 1.0f}; }
  static constexpr RGBAColor red() noexcept { return {1.0f, 0.0f, 0.0f, 1.0f}; }
  static constexpr RGBAColor green() noexcept { return {0.0f, 1.0f, 0.0f, 1.0f}; }
  static constexpr RGBAColor blue() noexcept { return {0.0f, 0.0f, 1.0f, 1.0f}; }
  static constexpr RGBAColor white() noexcept { return {1.0f, 1.0f, 1.0f, 1.0f}; }
  static constexpr RGBAColor black() noexcept { return {0.0f, 0.0f, 0.0f, 1.0f}; }
  static constexpr RGBAColor transparent() noexcept { return {0.0f, 0.0f, 0.0f, 0.0f}; }

  uint8_t r_u8() const noexcept {
    return static_cast<uint8_t>(std::round(std::clamp(red, 0.0f, 1.0f) * 255.0f));
  }
  uint8_t g_u8() const noexcept {
    return static_cast<uint8_t>(std::round(std::clamp(green, 0.0f, 1.0f) * 255.0f));
  }
  uint8_t b_u8() const noexcept {
    return static_cast<uint8_t>(std::round(std::clamp(blue, 0.0f, 1.0f) * 255.0f));
  }
  uint8_t a_u8() const noexcept {
    return static_cast<uint8_t>(std::round(std::clamp(alpha, 0.0f, 1.0f) * 255.0f));
  }

  std::string to_hex() const {
    char buf[16];
    if (a_u8() == 255) {
      std::snprintf(buf, sizeof(buf), "#%02x%02x%02x", r_u8(), g_u8(), b_u8());
    } else {
      std::snprintf(buf, sizeof(buf), "#%02x%02x%02x%02x", r_u8(), g_u8(),
                    b_u8(), a_u8());
    }
    return std::string(buf);
  }

  bool operator==(const RGBAColor& o) const noexcept {
    return std::fabs(red - o.red) < 1e-4f &&
           std::fabs(green - o.green) < 1e-4f &&
           std::fabs(blue - o.blue) < 1e-4f &&
           std::fabs(alpha - o.alpha) < 1e-4f;
  }
  bool operator!=(const RGBAColor& o) const noexcept { return !(*this == o); }
};

struct HSLColor {
  float hue{0.0f};         // 0..360 градусов
  float saturation{0.0f};  // 0..1
  float lightness{0.0f};   // 0..1
  float alpha{1.0f};
};

struct HWBColor {
  float hue{0.0f};        // 0..360
  float whiteness{0.0f};  // 0..1
  float blackness{0.0f};  // 0..1
  float alpha{1.0f};
};

struct OklabColor {
  float l{0.0f};
  float a{0.0f};
  float b{0.0f};
  float alpha{1.0f};
};

struct OklchColor {
  float l{0.0f};
  float c{0.0f};
  float h{0.0f};  // градусы
  float alpha{1.0f};
};

struct LabColor {
  float l{0.0f};
  float a{0.0f};
  float b{0.0f};
  float alpha{1.0f};
};

}  // namespace style::color

/* MPL 2.0 - style/values/specified/color
 *
 * Специфицированное значение цвета CSS (перевод servo/components/style/values/specified/color.rs).
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "style/color/convert.hpp"
#include "style/color/types.hpp"

namespace style::values::specified {

enum class ColorTag : uint8_t {
  Hex = 0,
  Rgba,
  Named,
  CurrentColor,
  Transparent,
};

struct SpecifiedColor {
  ColorTag tag{ColorTag::Rgba};
  style::color::RGBAColor rgba{style::color::RGBAColor::black()};

  static constexpr SpecifiedColor hex(uint8_t r, uint8_t g, uint8_t b,
                                      uint8_t a = 255) noexcept {
    SpecifiedColor sc;
    sc.tag = ColorTag::Hex;
    sc.rgba = style::color::RGBAColor::from_u8(r, g, b, a);
    return sc;
  }

  static constexpr SpecifiedColor from_rgba(style::color::RGBAColor c) noexcept {
    SpecifiedColor sc;
    sc.tag = ColorTag::Rgba;
    sc.rgba = c;
    return sc;
  }

  static constexpr SpecifiedColor current_color() noexcept {
    SpecifiedColor sc;
    sc.tag = ColorTag::CurrentColor;
    return sc;
  }

  static constexpr SpecifiedColor transparent() noexcept {
    SpecifiedColor sc;
    sc.tag = ColorTag::Transparent;
    sc.rgba = style::color::RGBAColor::transparent();
    return sc;
  }

  constexpr bool is_current_color() const noexcept {
    return tag == ColorTag::CurrentColor;
  }

  style::color::RGBAColor resolve(
      const style::color::RGBAColor& current) const noexcept {
    return is_current_color() ? current : rgba;
  }

  static std::optional<SpecifiedColor> parse(std::string_view input) {
    while (!input.empty() && input.front() == ' ') input.remove_prefix(1);
    while (!input.empty() && input.back() == ' ') input.remove_suffix(1);
    std::string lower;
    for (unsigned char c : input) lower.push_back(static_cast<char>(std::tolower(c)));
    if (lower == "currentcolor") return current_color();
    if (lower == "transparent") return transparent();
    auto parsed = style::color::parse_css_color(input);
    if (!parsed) return std::nullopt;
    SpecifiedColor sc;
    sc.tag = (!lower.empty() && lower[0] == '#') ? ColorTag::Hex : ColorTag::Rgba;
    sc.rgba = *parsed;
    return sc;
  }
};

}  // namespace style::values::specified

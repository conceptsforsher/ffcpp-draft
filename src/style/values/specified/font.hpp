/* MPL 2.0 - style/values/specified/font
 *
 * Специфицированные свойства шрифтов CSS Fonts Level 4
 * (перевод servo/components/style/values/specified/font.rs).
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace style::values::specified {

enum class FontStyle : uint8_t {
  Normal = 0,
  Italic,
  Oblique,
};

struct FontWeight {
  float value{400.0f};  // 1..1000 (400 = normal, 700 = bold)

  static constexpr FontWeight normal() noexcept { return {400.0f}; }
  static constexpr FontWeight bold() noexcept { return {700.0f}; }
};

struct FontFamilyList {
  std::vector<std::string> families{"sans-serif"};
};

}  // namespace style::values::specified

namespace style {
using values::specified::FontStyle;
}  // namespace style

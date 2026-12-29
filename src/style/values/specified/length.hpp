/* MPL 2.0 - style/values/specified/length
 *
 * Специфицированные длины и проценты CSS Values & Units Level 4
 * (перевод servo/components/style/values/specified/length.rs).
 */
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace style::values::specified {

enum class LengthUnit : uint8_t {
  Px = 0,
  In,
  Cm,
  Mm,
  Q,
  Pt,
  Pc,
  Em,
  Rem,
  Ex,
  Ch,
  Lh,
  Rlh,
  Vw,
  Vh,
  Vmin,
  Vmax,
  Vi,
  Vb,
  Percent,
  None,
};

struct Length {
  enum class Tag : uint8_t {
    Absolute = 0,
    FontRelative,
    ViewportPercentage,
    Calc,
    Auto,
  };

  Tag tag{Tag::Absolute};
  LengthUnit unit{LengthUnit::Px};
  float absolute_value{0.0f};
  float value{0.0f};

  static constexpr Length px(float v) noexcept {
    Length l;
    l.tag = Tag::Absolute;
    l.unit = LengthUnit::Px;
    l.absolute_value = v;
    l.value = v;
    return l;
  }

  static constexpr Length em(float v) noexcept {
    Length l;
    l.tag = Tag::FontRelative;
    l.unit = LengthUnit::Em;
    l.value = v;
    return l;
  }

  static constexpr Length rem(float v) noexcept {
    Length l;
    l.tag = Tag::FontRelative;
    l.unit = LengthUnit::Rem;
    l.value = v;
    return l;
  }

  static constexpr Length vw(float v) noexcept {
    Length l;
    l.tag = Tag::ViewportPercentage;
    l.unit = LengthUnit::Vw;
    l.value = v;
    return l;
  }

  static constexpr Length vh(float v) noexcept {
    Length l;
    l.tag = Tag::ViewportPercentage;
    l.unit = LengthUnit::Vh;
    l.value = v;
    return l;
  }

  static constexpr Length zero() noexcept { return px(0.0f); }

  static constexpr Length auto_() noexcept {
    Length l;
    l.tag = Tag::Auto;
    l.unit = LengthUnit::None;
    return l;
  }

  constexpr bool is_zero() const noexcept {
    return tag != Tag::Auto && value == 0.0f && absolute_value == 0.0f;
  }
  constexpr bool is_auto() const noexcept { return tag == Tag::Auto; }

  float to_px(float font_size = 16.0f, float root_font_size = 16.0f,
              float vw_px = 1280.0f, float vh_px = 720.0f) const noexcept {
    if (tag == Tag::Auto) return 0.0f;
    switch (unit) {
      case LengthUnit::Px: return value;
      case LengthUnit::In: return value * 96.0f;
      case LengthUnit::Cm: return value * (96.0f / 2.54f);
      case LengthUnit::Mm: return value * (96.0f / 25.4f);
      case LengthUnit::Q: return value * (96.0f / 101.6f);
      case LengthUnit::Pt: return value * (96.0f / 72.0f);
      case LengthUnit::Pc: return value * 16.0f;
      case LengthUnit::Em: return value * font_size;
      case LengthUnit::Rem: return value * root_font_size;
      case LengthUnit::Ex: return value * font_size * 0.5f;
      case LengthUnit::Ch: return value * font_size * 0.5f;
      case LengthUnit::Lh: return value * font_size * 1.2f;
      case LengthUnit::Rlh: return value * root_font_size * 1.2f;
      case LengthUnit::Vw:
      case LengthUnit::Vi: return value * vw_px / 100.0f;
      case LengthUnit::Vh:
      case LengthUnit::Vb: return value * vh_px / 100.0f;
      case LengthUnit::Vmin: return value * std::min(vw_px, vh_px) / 100.0f;
      case LengthUnit::Vmax: return value * std::max(vw_px, vh_px) / 100.0f;
      default: return value;
    }
  }
};

// Реализация в src/style/properties/properties.cpp (во избежание циклического include с calc.hpp).
float ResolveCalcLengthPx(std::string_view expr, float containing_px,
                          float font_size, float root_font_size,
                          float vw_px, float vh_px);

struct LengthPercentage {
  bool is_percentage{false};
  bool is_auto{false};
  bool is_calc{false};
  float percentage{0.0f};  // 0.5f для 50%
  Length length{Length::zero()};
  std::string calc_expr;
  float calc_font_size{16.0f};
  float calc_root_font_size{16.0f};
  float calc_vw{1280.0f};
  float calc_vh{720.0f};

  static LengthPercentage px(float v) noexcept {
    LengthPercentage lp;
    lp.is_percentage = false;
    lp.length = Length::px(v);
    return lp;
  }

  static LengthPercentage percent(float pct) noexcept {
    LengthPercentage lp;
    lp.is_percentage = true;
    lp.percentage = pct / 100.0f;
    return lp;
  }

  static LengthPercentage auto_() noexcept {
    LengthPercentage lp;
    lp.is_auto = true;
    lp.length = Length::auto_();
    return lp;
  }

  static LengthPercentage calc(std::string expr, float font_size,
                               float root_font_size, float vw, float vh) {
    LengthPercentage lp;
    lp.is_calc = true;
    lp.calc_expr = std::move(expr);
    lp.calc_font_size = font_size;
    lp.calc_root_font_size = root_font_size;
    lp.calc_vw = vw;
    lp.calc_vh = vh;
    return lp;
  }

  float resolve(float containing_px, float font_size = 16.0f,
                float root_font_size = 16.0f, float vw_px = 1280.0f,
                float vh_px = 720.0f) const {
    if (is_auto) return 0.0f;
    if (is_calc) {
      return ResolveCalcLengthPx(calc_expr, containing_px, calc_font_size,
                                 calc_root_font_size, calc_vw, calc_vh);
    }
    if (is_percentage) return percentage * containing_px;
    return length.to_px(font_size, root_font_size, vw_px, vh_px);
  }
};

struct ParsedDim {
  bool ok{false};
  bool is_auto{false};
  bool is_percentage{false};
  float value{0.0f};
  LengthUnit unit{LengthUnit::Px};
  std::string unit_str;
};

inline ParsedDim parse_dim(std::string_view input) {
  while (!input.empty() && std::isspace(static_cast<unsigned char>(input.front()))) {
    input.remove_prefix(1);
  }
  while (!input.empty() && std::isspace(static_cast<unsigned char>(input.back()))) {
    input.remove_suffix(1);
  }
  ParsedDim res;
  if (input.empty()) return res;
  std::string lower;
  lower.reserve(input.size());
  for (unsigned char c : input) lower.push_back(static_cast<char>(std::tolower(c)));

  if (lower == "auto") {
    res.ok = true;
    res.is_auto = true;
    res.unit = LengthUnit::None;
    return res;
  }

  char* endp = nullptr;
  float val = std::strtof(lower.c_str(), &endp);
  if (!endp || endp == lower.c_str()) return res;

  std::string u(endp);
  res.value = val;
  res.unit_str = u;
  if (u.empty()) {
    res.ok = (val == 0.0f);
    res.unit = LengthUnit::Px;
    return res;
  }
  if (u == "%") {
    res.ok = true;
    res.is_percentage = true;
    res.unit = LengthUnit::Percent;
    return res;
  }
  if (u == "px") res.unit = LengthUnit::Px;
  else if (u == "em") res.unit = LengthUnit::Em;
  else if (u == "rem") res.unit = LengthUnit::Rem;
  else if (u == "ex") res.unit = LengthUnit::Ex;
  else if (u == "ch") res.unit = LengthUnit::Ch;
  else if (u == "lh") res.unit = LengthUnit::Lh;
  else if (u == "rlh") res.unit = LengthUnit::Rlh;
  else if (u == "vw" || u == "svw" || u == "lvw" || u == "dvw") res.unit = LengthUnit::Vw;
  else if (u == "vh" || u == "svh" || u == "lvh" || u == "dvh") res.unit = LengthUnit::Vh;
  else if (u == "vmin" || u == "svmin" || u == "lvmin" || u == "dvmin") res.unit = LengthUnit::Vmin;
  else if (u == "vmax" || u == "svmax" || u == "lvmax" || u == "dvmax") res.unit = LengthUnit::Vmax;
  else if (u == "vi") res.unit = LengthUnit::Vi;
  else if (u == "vb") res.unit = LengthUnit::Vb;
  else if (u == "in") res.unit = LengthUnit::In;
  else if (u == "cm") res.unit = LengthUnit::Cm;
  else if (u == "mm") res.unit = LengthUnit::Mm;
  else if (u == "q") res.unit = LengthUnit::Q;
  else if (u == "pt") res.unit = LengthUnit::Pt;
  else if (u == "pc") res.unit = LengthUnit::Pc;
  else return res;

  res.ok = true;
  return res;
}

inline float dim_to_px(const ParsedDim& d, float font_size = 16.0f,
                       float root_font_size = 16.0f, float vw = 1280.0f,
                       float vh = 720.0f, float pct_basis = 0.0f) noexcept {
  if (!d.ok || d.is_auto) return 0.0f;
  if (d.is_percentage) return d.value * pct_basis / 100.0f;
  Length l;
  l.unit = d.unit;
  l.value = d.value;
  l.absolute_value = d.value;
  return l.to_px(font_size, root_font_size, vw, vh);
}

}  // namespace style::values::specified

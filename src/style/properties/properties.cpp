/* MPL 2.0 - style/properties
 *
 * Реализация реестра CSS-свойств, раскрытия шортхэндов, подстановки var(),
 * обнаружения циклов пользовательских свойств и вычисления ComputedValues.
 */
#include "style/properties/properties.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <unordered_set>

#include "style/color/convert.hpp"
#include "style/cssparser/tokenizer.hpp"
#include "style/values/animated/transform.hpp"
#include "style/values/generics/calc.hpp"
#include "style/values/specified/length.hpp"

namespace style::properties {

namespace {

struct PropMeta {
  PropertyId id;
  const char* name;
  const char* initial;
  bool inherited;
  bool shorthand;
};

constexpr PropMeta kPropTable[] = {
    {PropertyId::width, "width", "auto", false, false},
    {PropertyId::min_width, "min-width", "auto", false, false},
    {PropertyId::max_width, "max-width", "none", false, false},
    {PropertyId::height, "height", "auto", false, false},
    {PropertyId::min_height, "min-height", "auto", false, false},
    {PropertyId::max_height, "max-height", "none", false, false},
    {PropertyId::margin, "margin", "0", false, true},
    {PropertyId::margin_top, "margin-top", "0", false, false},
    {PropertyId::margin_right, "margin-right", "0", false, false},
    {PropertyId::margin_bottom, "margin-bottom", "0", false, false},
    {PropertyId::margin_left, "margin-left", "0", false, false},
    {PropertyId::padding, "padding", "0", false, true},
    {PropertyId::padding_top, "padding-top", "0", false, false},
    {PropertyId::padding_right, "padding-right", "0", false, false},
    {PropertyId::padding_bottom, "padding-bottom", "0", false, false},
    {PropertyId::padding_left, "padding-left", "0", false, false},
    {PropertyId::border, "border", "medium none currentcolor", false, true},
    {PropertyId::border_top, "border-top", "medium none currentcolor", false, true},
    {PropertyId::border_right, "border-right", "medium none currentcolor", false, true},
    {PropertyId::border_bottom, "border-bottom", "medium none currentcolor", false, true},
    {PropertyId::border_left, "border-left", "medium none currentcolor", false, true},
    {PropertyId::border_width, "border-width", "medium", false, true},
    {PropertyId::border_top_width, "border-top-width", "medium", false, false},
    {PropertyId::border_right_width, "border-right-width", "medium", false, false},
    {PropertyId::border_bottom_width, "border-bottom-width", "medium", false, false},
    {PropertyId::border_left_width, "border-left-width", "medium", false, false},
    {PropertyId::border_style, "border-style", "none", false, true},
    {PropertyId::border_top_style, "border-top-style", "none", false, false},
    {PropertyId::border_right_style, "border-right-style", "none", false, false},
    {PropertyId::border_bottom_style, "border-bottom-style", "none", false, false},
    {PropertyId::border_left_style, "border-left-style", "none", false, false},
    {PropertyId::border_color, "border-color", "currentcolor", false, true},
    {PropertyId::border_top_color, "border-top-color", "currentcolor", false, false},
    {PropertyId::border_right_color, "border-right-color", "currentcolor", false, false},
    {PropertyId::border_bottom_color, "border-bottom-color", "currentcolor", false, false},
    {PropertyId::border_left_color, "border-left-color", "currentcolor", false, false},
    {PropertyId::border_radius, "border-radius", "0", false, true},
    {PropertyId::border_top_left_radius, "border-top-left-radius", "0", false, false},
    {PropertyId::border_top_right_radius, "border-top-right-radius", "0", false, false},
    {PropertyId::border_bottom_right_radius, "border-bottom-right-radius", "0", false, false},
    {PropertyId::border_bottom_left_radius, "border-bottom-left-radius", "0", false, false},
    {PropertyId::display, "display", "inline", false, false},
    {PropertyId::position, "position", "static", false, false},
    {PropertyId::top, "top", "auto", false, false},
    {PropertyId::right, "right", "auto", false, false},
    {PropertyId::bottom, "bottom", "auto", false, false},
    {PropertyId::left, "left", "auto", false, false},
    {PropertyId::inset, "inset", "auto", false, true},
    {PropertyId::z_index, "z-index", "auto", false, false},
    {PropertyId::float_prop, "float", "none", false, false},
    {PropertyId::clear, "clear", "none", false, false},
    {PropertyId::overflow, "overflow", "visible", false, true},
    {PropertyId::overflow_x, "overflow-x", "visible", false, false},
    {PropertyId::overflow_y, "overflow-y", "visible", false, false},
    {PropertyId::visibility, "visibility", "visible", true, false},
    {PropertyId::opacity, "opacity", "1", false, false},
    {PropertyId::box_sizing, "box-sizing", "content-box", false, false},
    {PropertyId::box_shadow, "box-shadow", "none", false, false},
    {PropertyId::color, "color", "black", true, false},
    {PropertyId::background, "background", "transparent", false, true},
    {PropertyId::background_color, "background-color", "transparent", false, false},
    {PropertyId::background_image, "background-image", "none", false, false},
    {PropertyId::background_position, "background-position", "0% 0%", false, false},
    {PropertyId::background_size, "background-size", "auto", false, false},
    {PropertyId::background_repeat, "background-repeat", "repeat", false, false},
    {PropertyId::font, "font", "normal 400 16px sans-serif", true, true},
    {PropertyId::font_size, "font-size", "16px", true, false},
    {PropertyId::font_weight, "font-weight", "400", true, false},
    {PropertyId::font_style, "font-style", "normal", true, false},
    {PropertyId::font_family, "font-family", "sans-serif", true, false},
    {PropertyId::line_height, "line-height", "normal", true, false},
    {PropertyId::text_align, "text-align", "start", true, false},
    {PropertyId::text_decoration, "text-decoration", "none", false, true},
    {PropertyId::text_decoration_line, "text-decoration-line", "none", false, false},
    {PropertyId::text_decoration_color, "text-decoration-color", "currentcolor", false, false},
    {PropertyId::text_decoration_style, "text-decoration-style", "solid", false, false},
    {PropertyId::text_transform, "text-transform", "none", true, false},
    {PropertyId::text_indent, "text-indent", "0", true, false},
    {PropertyId::letter_spacing, "letter-spacing", "normal", true, false},
    {PropertyId::word_spacing, "word-spacing", "normal", true, false},
    {PropertyId::white_space, "white-space", "normal", true, false},
    {PropertyId::direction, "direction", "ltr", true, false},
    {PropertyId::writing_mode, "writing-mode", "horizontal-tb", true, false},
    {PropertyId::flex, "flex", "0 1 auto", false, true},
    {PropertyId::flex_direction, "flex-direction", "row", false, false},
    {PropertyId::flex_wrap, "flex-wrap", "nowrap", false, false},
    {PropertyId::flex_flow, "flex-flow", "row nowrap", false, true},
    {PropertyId::flex_grow, "flex-grow", "0", false, false},
    {PropertyId::flex_shrink, "flex-shrink", "1", false, false},
    {PropertyId::flex_basis, "flex-basis", "auto", false, false},
    {PropertyId::justify_content, "justify-content", "flex-start", false, false},
    {PropertyId::align_items, "align-items", "stretch", false, false},
    {PropertyId::align_self, "align-self", "auto", false, false},
    {PropertyId::align_content, "align-content", "normal", false, false},
    {PropertyId::order, "order", "0", false, false},
    {PropertyId::gap, "gap", "0", false, true},
    {PropertyId::row_gap, "row-gap", "0", false, false},
    {PropertyId::column_gap, "column-gap", "0", false, false},
    {PropertyId::grid_template_columns, "grid-template-columns", "none", false, false},
    {PropertyId::grid_template_rows, "grid-template-rows", "none", false, false},
    {PropertyId::grid_column, "grid-column", "auto", false, false},
    {PropertyId::grid_row, "grid-row", "auto", false, false},
    {PropertyId::transform, "transform", "none", false, false},
    {PropertyId::outline, "outline", "medium none currentcolor", false, true},
    {PropertyId::outline_width, "outline-width", "medium", false, false},
    {PropertyId::outline_style, "outline-style", "none", false, false},
    {PropertyId::outline_color, "outline-color", "currentcolor", false, false},
    {PropertyId::transition, "transition", "all 0s ease 0s", false, true},
    {PropertyId::transition_property, "transition-property", "all", false, false},
    {PropertyId::transition_duration, "transition-duration", "0s", false, false},
    {PropertyId::transition_timing_function, "transition-timing-function", "ease", false, false},
    {PropertyId::transition_delay, "transition-delay", "0s", false, false},
    {PropertyId::animation, "animation", "none", false, true},
    {PropertyId::animation_name, "animation-name", "none", false, false},
    {PropertyId::animation_duration, "animation-duration", "0s", false, false},
    {PropertyId::animation_timing_function, "animation-timing-function", "ease", false, false},
    {PropertyId::animation_delay, "animation-delay", "0s", false, false},
    {PropertyId::animation_iteration_count, "animation-iteration-count", "1", false, false},
    {PropertyId::cursor, "cursor", "auto", true, false},
    {PropertyId::pointer_events, "pointer-events", "auto", true, false},
    {PropertyId::user_select, "user-select", "auto", false, false},
    {PropertyId::list_style_type, "list-style-type", "disc", true, false},
    {PropertyId::content, "content", "normal", false, false},
    {PropertyId::counter_reset, "counter-reset", "none", false, false},
    {PropertyId::counter_increment, "counter-increment", "none", false, false},
    {PropertyId::vertical_align, "vertical-align", "baseline", false, false},
    {PropertyId::table_layout, "table-layout", "auto", false, false},
    {PropertyId::border_collapse, "border-collapse", "separate", true, false},
    {PropertyId::border_spacing, "border-spacing", "0", true, false},
    {PropertyId::filter, "filter", "none", false, false},
    {PropertyId::mix_blend_mode, "mix-blend-mode", "normal", false, false},
    {PropertyId::text_overflow, "text-overflow", "clip", false, false},
    {PropertyId::aspect_ratio, "aspect-ratio", "auto", false, false},
    {PropertyId::container, "container", "none / normal", false, true},
    {PropertyId::container_type, "container-type", "normal", false, false},
    {PropertyId::container_name, "container-name", "none", false, false},
    {PropertyId::clip_path, "clip-path", "none", false, false},
};

static_assert(sizeof(kPropTable) / sizeof(kPropTable[0]) ==
                  static_cast<size_t>(PropertyId::COUNT),
              "PropertyId count mismatch with kPropTable");

std::string Trim(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
    s.remove_prefix(1);
  }
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
    s.remove_suffix(1);
  }
  return std::string(s);
}

std::string ToLower(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

// Разбиение CSS-значения по пробелам верхнего уровня (не внутри скобок/кавычек).
std::vector<std::string> SplitWhitespaceTopLevel(std::string_view s) {
  std::vector<std::string> out;
  size_t i = 0;
  const size_t n = s.size();
  while (i < n) {
    while (i < n && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    if (i >= n) break;
    size_t start = i;
    int depth = 0;
    char quote = 0;
    while (i < n) {
      char c = s[i];
      if (quote) {
        if (c == '\\' && i + 1 < n) ++i;
        else if (c == quote) quote = 0;
      } else if (c == '"' || c == '\'') {
        quote = c;
      } else if (c == '(') {
        ++depth;
      } else if (c == ')' && depth > 0) {
        --depth;
      } else if (depth == 0 && std::isspace(static_cast<unsigned char>(c))) {
        break;
      }
      ++i;
    }
    out.emplace_back(s.substr(start, i - start));
  }
  return out;
}

bool IsBorderStyleKeyword(std::string_view s) noexcept {
  return s == "none" || s == "hidden" || s == "dotted" || s == "dashed" ||
         s == "solid" || s == "double" || s == "groove" || s == "ridge" ||
         s == "inset" || s == "outset";
}

bool IsBorderWidthKeyword(std::string_view s) noexcept {
  return s == "thin" || s == "medium" || s == "thick";
}

values::specified::BorderStyle ParseBorderStyle(std::string_view s) noexcept {
  if (s == "hidden") return values::specified::BorderStyle::Hidden;
  if (s == "dotted") return values::specified::BorderStyle::Dotted;
  if (s == "dashed") return values::specified::BorderStyle::Dashed;
  if (s == "solid") return values::specified::BorderStyle::Solid;
  if (s == "double") return values::specified::BorderStyle::Double;
  if (s == "groove") return values::specified::BorderStyle::Groove;
  if (s == "ridge") return values::specified::BorderStyle::Ridge;
  if (s == "inset") return values::specified::BorderStyle::Inset;
  if (s == "outset") return values::specified::BorderStyle::Outset;
  return values::specified::BorderStyle::None;
}

float ParseBorderWidthPx(std::string_view s, float font_size,
                         float root_font_size, float vw, float vh) noexcept {
  std::string l = ToLower(Trim(s));
  if (l == "thin") return 1.0f;
  if (l == "medium") return 3.0f;
  if (l == "thick") return 5.0f;
  auto d = values::specified::parse_dim(l);
  if (d.ok && !d.is_auto && !d.is_percentage) {
    return std::max(0.0f, values::specified::dim_to_px(d, font_size,
                                                       root_font_size, vw, vh));
  }
  return 0.0f;
}

float ParseLengthPxOrCalc(std::string_view val, float font_size,
                          float root_font_size, float vw, float vh,
                          float pct_basis = 0.0f) {
  std::string l = ToLower(Trim(val));
  if (l.rfind("calc(", 0) == 0 || l.rfind("min(", 0) == 0 ||
      l.rfind("max(", 0) == 0 || l.rfind("clamp(", 0) == 0) {
    auto res = values::generics::calc::evaluate_calc_px(
        l, pct_basis, font_size, root_font_size, vw, vh);
    if (res) return *res;
  }
  auto d = values::specified::parse_dim(l);
  if (d.ok) {
    return values::specified::dim_to_px(d, font_size, root_font_size, vw, vh,
                                        pct_basis);
  }
  return 0.0f;
}

values::specified::LengthPercentage ParseLengthPercentage(
    std::string_view val, float font_size, float root_font_size, float vw,
    float vh) {
  std::string l = ToLower(Trim(val));
  if (l == "auto") return values::specified::LengthPercentage::auto_();
  if (l.rfind("calc(", 0) == 0 || l.rfind("min(", 0) == 0 ||
      l.rfind("max(", 0) == 0 || l.rfind("clamp(", 0) == 0) {
    // Если выражение содержит проценты, откладываем вычисление до layout (против containing_px)
    if (l.find('%') != std::string::npos) {
      return values::specified::LengthPercentage::calc(l, font_size,
                                                       root_font_size, vw, vh);
    }
    auto res = values::generics::calc::evaluate_calc_px(l, 0.0f, font_size,
                                                        root_font_size, vw, vh);
    if (res) return values::specified::LengthPercentage::px(*res);
  }
  auto d = values::specified::parse_dim(l);
  if (!d.ok || d.is_auto) return values::specified::LengthPercentage::auto_();
  if (d.is_percentage) return values::specified::LengthPercentage::percent(d.value);
  return values::specified::LengthPercentage::px(
      values::specified::dim_to_px(d, font_size, root_font_size, vw, vh));
}

// Разбор 4-стороннего шортхэнда (1, 2, 3 или 4 значения -> top, right, bottom, left).
std::array<std::string, 4> ExpandFourSides(const std::vector<std::string>& toks) {
  if (toks.empty()) return {"0", "0", "0", "0"};
  if (toks.size() == 1) return {toks[0], toks[0], toks[0], toks[0]};
  if (toks.size() == 2) return {toks[0], toks[1], toks[0], toks[1]};
  if (toks.size() == 3) return {toks[0], toks[1], toks[2], toks[1]};
  return {toks[0], toks[1], toks[2], toks[3]};
}

}  // namespace

const char* property_name(PropertyId id) noexcept {
  size_t idx = static_cast<size_t>(id);
  if (idx >= static_cast<size_t>(PropertyId::COUNT)) return "";
  return kPropTable[idx].name;
}

const char* initial_value(PropertyId id) noexcept {
  size_t idx = static_cast<size_t>(id);
  if (idx >= static_cast<size_t>(PropertyId::COUNT)) return "";
  return kPropTable[idx].initial;
}

bool is_inherited(PropertyId id) noexcept {
  size_t idx = static_cast<size_t>(id);
  if (idx >= static_cast<size_t>(PropertyId::COUNT)) return false;
  return kPropTable[idx].inherited;
}

PropertyType property_type(PropertyId id) noexcept {
  size_t idx = static_cast<size_t>(id);
  if (idx >= static_cast<size_t>(PropertyId::COUNT)) return PropertyType::Custom;
  return kPropTable[idx].shorthand ? PropertyType::Shorthand
                                   : PropertyType::Longhand;
}

std::optional<PropertyId> property_from_name(std::string_view name) {
  static const std::unordered_map<std::string, PropertyId> kMap = [] {
    std::unordered_map<std::string, PropertyId> m;
    for (const auto& meta : kPropTable) {
      m.emplace(meta.name, meta.id);
    }
    return m;
  }();
  std::string key = ToLower(Trim(name));
  auto it = kMap.find(key);
  if (it == kMap.end()) return std::nullopt;
  return it->second;
}

std::optional<CSSWideKeyword> parse_css_wide_keyword(std::string_view value) {
  std::string l = ToLower(Trim(value));
  if (l == "inherit") return CSSWideKeyword::Inherit;
  if (l == "initial") return CSSWideKeyword::Initial;
  if (l == "unset") return CSSWideKeyword::Unset;
  if (l == "revert") return CSSWideKeyword::Revert;
  if (l == "revert-layer") return CSSWideKeyword::RevertLayer;
  return std::nullopt;
}

std::vector<std::string> get_shorthand_longhands(std::string_view shorthand) {
  std::string l = ToLower(Trim(shorthand));
  if (l == "margin")
    return {"margin-top", "margin-right", "margin-bottom", "margin-left"};
  if (l == "padding")
    return {"padding-top", "padding-right", "padding-bottom", "padding-left"};
  if (l == "inset") return {"top", "right", "bottom", "left"};
  if (l == "border")
    return {"border-top-width", "border-right-width", "border-bottom-width",
            "border-left-width", "border-top-style", "border-right-style",
            "border-bottom-style", "border-left-style", "border-top-color",
            "border-right-color", "border-bottom-color", "border-left-color"};
  if (l == "border-top")
    return {"border-top-width", "border-top-style", "border-top-color"};
  if (l == "border-right")
    return {"border-right-width", "border-right-style", "border-right-color"};
  if (l == "border-bottom")
    return {"border-bottom-width", "border-bottom-style", "border-bottom-color"};
  if (l == "border-left")
    return {"border-left-width", "border-left-style", "border-left-color"};
  if (l == "border-width")
    return {"border-top-width", "border-right-width", "border-bottom-width",
            "border-left-width"};
  if (l == "border-style")
    return {"border-top-style", "border-right-style", "border-bottom-style",
            "border-left-style"};
  if (l == "border-color")
    return {"border-top-color", "border-right-color", "border-bottom-color",
            "border-left-color"};
  if (l == "border-radius")
    return {"border-top-left-radius", "border-top-right-radius",
            "border-bottom-right-radius", "border-bottom-left-radius"};
  if (l == "background")
    return {"background-color", "background-image", "background-position",
            "background-size", "background-repeat"};
  if (l == "font")
    return {"font-style", "font-weight", "font-size", "line-height",
            "font-family"};
  if (l == "flex") return {"flex-grow", "flex-shrink", "flex-basis"};
  if (l == "flex-flow") return {"flex-direction", "flex-wrap"};
  if (l == "gap") return {"row-gap", "column-gap"};
  if (l == "overflow") return {"overflow-x", "overflow-y"};
  if (l == "outline")
    return {"outline-width", "outline-style", "outline-color"};
  if (l == "text-decoration")
    return {"text-decoration-line", "text-decoration-style",
            "text-decoration-color"};
  if (l == "transition")
    return {"transition-property", "transition-duration",
            "transition-timing-function", "transition-delay"};
  if (l == "animation")
    return {"animation-name", "animation-duration",
            "animation-timing-function", "animation-delay",
            "animation-iteration-count"};
  if (l == "container")
    return {"container-name", "container-type"};
  return {};
}

std::vector<std::pair<std::string, std::string>> expand_shorthand(
    std::string_view name, std::string_view value) {
  std::string prop = ToLower(Trim(name));
  std::string val = Trim(value);
  std::vector<std::pair<std::string, std::string>> out;

  // Прокидываем CSS-wide keywords во все longhands.
  if (parse_css_wide_keyword(val).has_value()) {
    auto lhs = get_shorthand_longhands(prop);
    if (!lhs.empty()) {
      for (const auto& lh : lhs) out.emplace_back(lh, val);
      return out;
    }
  }

  auto toks = SplitWhitespaceTopLevel(val);

  if (prop == "margin" || prop == "padding" || prop == "inset" ||
      prop == "border-width" || prop == "border-style" ||
      prop == "border-color") {
    auto sides = ExpandFourSides(toks);
    auto lhs = get_shorthand_longhands(prop);
    for (size_t i = 0; i < 4 && i < lhs.size(); ++i) {
      out.emplace_back(lhs[i], sides[i]);
    }
    return out;
  }

  if (prop == "border-radius") {
    auto sides = ExpandFourSides(toks);
    out.emplace_back("border-top-left-radius", sides[0]);
    out.emplace_back("border-top-right-radius", sides[1]);
    out.emplace_back("border-bottom-right-radius", sides[2]);
    out.emplace_back("border-bottom-left-radius", sides[3]);
    return out;
  }

  if (prop == "border" || prop == "border-top" || prop == "border-right" ||
      prop == "border-bottom" || prop == "border-left") {
    std::string bw = "medium", bs = "none", bc = "currentcolor";
    for (const auto& t : toks) {
      std::string lt = ToLower(t);
      if (IsBorderStyleKeyword(lt)) {
        bs = lt;
      } else if (IsBorderWidthKeyword(lt) ||
                 values::specified::parse_dim(lt).ok) {
        bw = lt;
      } else {
        bc = t;
      }
    }
    auto emitSide = [&](const char* side) {
      out.emplace_back(std::string("border-") + side + "-width", bw);
      out.emplace_back(std::string("border-") + side + "-style", bs);
      out.emplace_back(std::string("border-") + side + "-color", bc);
    };
    if (prop == "border") {
      emitSide("top");
      emitSide("right");
      emitSide("bottom");
      emitSide("left");
    } else {
      emitSide(prop.c_str() + 7);  // пропускаем "border-"
    }
    return out;
  }

  if (prop == "overflow") {
    if (toks.size() == 1) {
      out.emplace_back("overflow-x", toks[0]);
      out.emplace_back("overflow-y", toks[0]);
    } else if (toks.size() >= 2) {
      out.emplace_back("overflow-x", toks[0]);
      out.emplace_back("overflow-y", toks[1]);
    }
    return out;
  }

  if (prop == "gap") {
    if (toks.size() == 1) {
      out.emplace_back("row-gap", toks[0]);
      out.emplace_back("column-gap", toks[0]);
    } else if (toks.size() >= 2) {
      out.emplace_back("row-gap", toks[0]);
      out.emplace_back("column-gap", toks[1]);
    }
    return out;
  }

  if (prop == "flex") {
    std::string l = ToLower(val);
    if (l == "none") {
      return {{"flex-grow", "0"}, {"flex-shrink", "0"}, {"flex-basis", "auto"}};
    }
    if (l == "auto") {
      return {{"flex-grow", "1"}, {"flex-shrink", "1"}, {"flex-basis", "auto"}};
    }
    if (l == "initial") {
      return {{"flex-grow", "0"}, {"flex-shrink", "1"}, {"flex-basis", "auto"}};
    }
    if (toks.size() == 1) {
      char* endp = nullptr;
      (void)std::strtof(toks[0].c_str(), &endp);
      if (endp && *endp == '\0') {
        return {{"flex-grow", toks[0]}, {"flex-shrink", "1"}, {"flex-basis", "0px"}};
      }
      return {{"flex-grow", "1"}, {"flex-shrink", "1"}, {"flex-basis", toks[0]}};
    }
    if (toks.size() == 2) {
      char* endp = nullptr;
      (void)std::strtof(toks[1].c_str(), &endp);
      if (endp && *endp == '\0') {
        return {{"flex-grow", toks[0]}, {"flex-shrink", toks[1]}, {"flex-basis", "0px"}};
      }
      return {{"flex-grow", toks[0]}, {"flex-shrink", "1"}, {"flex-basis", toks[1]}};
    }
    if (toks.size() >= 3) {
      return {{"flex-grow", toks[0]}, {"flex-shrink", toks[1]}, {"flex-basis", toks[2]}};
    }
    return out;
  }

  if (prop == "flex-flow") {
    for (const auto& t : toks) {
      std::string lt = ToLower(t);
      if (lt == "row" || lt == "row-reverse" || lt == "column" ||
          lt == "column-reverse") {
        out.emplace_back("flex-direction", lt);
      } else if (lt == "nowrap" || lt == "wrap" || lt == "wrap-reverse") {
        out.emplace_back("flex-wrap", lt);
      }
    }
    return out;
  }

  if (prop == "background") {
    std::string bgCol = "transparent";
    std::string bgImg = "none";
    for (const auto& t : toks) {
      std::string lt = ToLower(t);
      if (lt.rfind("url(", 0) == 0 || lt.find("gradient(") != std::string::npos) {
        bgImg = t;
      } else if (color::parse_css_color(lt).has_value() || lt == "transparent") {
        bgCol = t;
      }
    }
    out.emplace_back("background-color", bgCol);
    out.emplace_back("background-image", bgImg);
    return out;
  }

  if (prop == "text-decoration") {
    for (const auto& t : toks) {
      std::string lt = ToLower(t);
      if (lt == "none" || lt == "underline" || lt == "overline" ||
          lt == "line-through") {
        out.emplace_back("text-decoration-line", lt);
      } else if (color::parse_css_color(lt).has_value()) {
        out.emplace_back("text-decoration-color", t);
      }
    }
    return out;
  }

  if (prop == "font") {
    // Базовый разбор font: [style] [weight] size[/line-height] family...
    size_t idx = 0;
    while (idx < toks.size()) {
      std::string lt = ToLower(toks[idx]);
      if (lt == "italic" || lt == "oblique") {
        out.emplace_back("font-style", lt);
        ++idx;
      } else if (lt == "bold" || lt == "bolder" || lt == "lighter" ||
                 (std::isdigit(static_cast<unsigned char>(lt[0])) &&
                  lt.find("px") == std::string::npos &&
                  lt.find("em") == std::string::npos &&
                  lt.find("pt") == std::string::npos &&
                  lt.find('%') == std::string::npos &&
                  lt.find('/') == std::string::npos)) {
        out.emplace_back("font-weight", lt);
        ++idx;
      } else {
        break;
      }
    }
    if (idx < toks.size()) {
      size_t slash = toks[idx].find('/');
      if (slash != std::string::npos) {
        out.emplace_back("font-size", toks[idx].substr(0, slash));
        out.emplace_back("line-height", toks[idx].substr(slash + 1));
      } else {
        out.emplace_back("font-size", toks[idx]);
      }
      ++idx;
    }
    if (idx < toks.size()) {
      std::string fam;
      for (; idx < toks.size(); ++idx) {
        if (!fam.empty()) fam.push_back(' ');
        fam.append(toks[idx]);
      }
      out.emplace_back("font-family", fam);
    }
    return out;
  }

  if (prop == "transition") {
    // Поддерживаем список переходов через запятую (например "opacity 1s linear, width 1s ease")
    auto layers = cssparser::SplitTopLevel(val, ',');
    std::string combinedProps;
    std::string dur = "0s";
    std::string delay = "0s";
    std::string timing = "ease";
    bool haveTiming = false;
    for (const auto& layer : layers) {
      auto ltoks = SplitWhitespaceTopLevel(layer);
      std::string lProp = "all";
      std::string lDur;
      std::string lDelay;
      std::string lTiming;
      int timeCount = 0;
      for (const auto& t : ltoks) {
        std::string lt = ToLower(t);
        bool isTime = (lt.size() >= 2 && lt.back() == 's' &&
                       (std::isdigit(static_cast<unsigned char>(lt[0])) || lt[0] == '.' || lt[0] == '-'));
        if (isTime) {
          if (timeCount == 0) lDur = lt;
          else if (timeCount == 1) lDelay = lt;
          ++timeCount;
        } else if (lt == "linear" || lt == "ease" || lt == "ease-in" ||
                   lt == "ease-out" || lt == "ease-in-out" ||
                   lt.rfind("cubic-bezier(", 0) == 0 || lt.rfind("steps(", 0) == 0) {
          lTiming = lt;
        } else if (!lt.empty()) {
          lProp = lt;
        }
      }
      if (!combinedProps.empty()) combinedProps += ", ";
      combinedProps += lProp;
      if (!haveTiming) {
        if (!lDur.empty()) dur = lDur;
        if (!lDelay.empty()) delay = lDelay;
        if (!lTiming.empty()) timing = lTiming;
        haveTiming = true;
      }
    }
    out.emplace_back("transition-property", combinedProps.empty() ? "all" : combinedProps);
    out.emplace_back("transition-duration", dur);
    out.emplace_back("transition-timing-function", timing);
    out.emplace_back("transition-delay", delay);
    return out;
  }

  if (prop == "container") {
    auto slash = val.find('/');
    if (slash != std::string::npos) {
      out.emplace_back("container-name", Trim(val.substr(0, slash)));
      out.emplace_back("container-type", Trim(val.substr(slash + 1)));
    } else {
      out.emplace_back("container-name", val);
    }
    return out;
  }

  if (prop == "animation") {
    std::string animName = "none";
    std::string dur = "0s";
    std::string delay = "0s";
    std::string timing = "ease";
    std::string iters = "1";
    int timeCount = 0;
    for (const auto& t : toks) {
      std::string lt = ToLower(t);
      bool isTime = (lt.size() >= 2 && lt.back() == 's' &&
                     (std::isdigit(static_cast<unsigned char>(lt[0])) || lt[0] == '.' || lt[0] == '-'));
      if (isTime) {
        if (timeCount == 0) dur = lt;
        else if (timeCount == 1) delay = lt;
        ++timeCount;
      } else if (lt == "linear" || lt == "ease" || lt == "ease-in" ||
                 lt == "ease-out" || lt == "ease-in-out" ||
                 lt.rfind("cubic-bezier(", 0) == 0 || lt.rfind("steps(", 0) == 0) {
        timing = lt;
      } else if (lt == "infinite" ||
                 (!lt.empty() && std::isdigit(static_cast<unsigned char>(lt[0])))) {
        iters = lt;
      } else if (lt != "normal" && lt != "reverse" && lt != "alternate" &&
                 lt != "alternate-reverse" && lt != "forwards" &&
                 lt != "backwards" && lt != "both" && lt != "running" &&
                 lt != "paused") {
        animName = t;
      }
    }
    out.emplace_back("animation-name", animName);
    out.emplace_back("animation-duration", dur);
    out.emplace_back("animation-timing-function", timing);
    out.emplace_back("animation-delay", delay);
    out.emplace_back("animation-iteration-count", iters);
    return out;
  }

  out.emplace_back(prop, val);
  return out;
}

//-----------------------------------------------------------------------------
// PropertyDeclarationBlock
//-----------------------------------------------------------------------------

void PropertyDeclarationBlock::add(std::string name, std::string value,
                                   bool important) {
  std::string trimmedName = Trim(name);
  if (trimmedName.empty()) return;
  // Пользовательские свойства (--*) регистрозависимы, обычные — в нижнем регистре.
  if (!(trimmedName.size() >= 2 && trimmedName[0] == '-' && trimmedName[1] == '-')) {
    trimmedName = ToLower(trimmedName);
  }
  PropertyDeclaration decl;
  decl.name = std::move(trimmedName);
  decl.value = Trim(value);
  decl.important = important;
  if (!decl.is_custom()) {
    decl.id = property_from_name(decl.name);
  }
  mDecls.push_back(std::move(decl));
}

PropertyDeclarationBlock PropertyDeclarationBlock::parse(
    std::string_view css_text) {
  PropertyDeclarationBlock block;
  std::string clean = cssparser::StripComments(css_text);
  for (const auto& entry : cssparser::SplitTopLevel(clean, ';')) {
    std::string trimmed = Trim(entry);
    if (trimmed.empty()) continue;
    size_t colon = trimmed.find(':');
    if (colon == std::string::npos) continue;
    std::string name = Trim(std::string_view(trimmed).substr(0, colon));
    std::string val = Trim(std::string_view(trimmed).substr(colon + 1));
    bool important = false;
    // Проверка суффикса !important (регистронезависимо, с пробелами после '!').
    size_t bang = val.rfind('!');
    if (bang != std::string::npos) {
      std::string after = ToLower(Trim(std::string_view(val).substr(bang + 1)));
      if (after == "important") {
        important = true;
        val = Trim(std::string_view(val).substr(0, bang));
      }
    }
    if (!name.empty()) {
      block.add(std::move(name), std::move(val), important);
    }
  }
  return block;
}

//-----------------------------------------------------------------------------
// CSS Custom Properties (--* / var()) с защитой от циклов (CSS Variables L1)
//-----------------------------------------------------------------------------

namespace {

std::optional<std::string> SubstituteImpl(
    std::string_view value,
    const std::unordered_map<std::string, std::string>& custom_props,
    std::unordered_set<std::string>& visiting, int depth, int max_depth) {
  if (depth > max_depth) return std::nullopt;
  std::string out;
  size_t pos = 0;
  const size_t n = value.size();
  while (pos < n) {
    // Поиск var(
    size_t idx = std::string_view::npos;
    for (size_t i = pos; i + 4 <= n; ++i) {
      if ((value[i] == 'v' || value[i] == 'V') &&
          (value[i + 1] == 'a' || value[i + 1] == 'A') &&
          (value[i + 2] == 'r' || value[i + 2] == 'R') &&
          value[i + 3] == '(') {
        if (i == 0 || (!std::isalnum(static_cast<unsigned char>(value[i - 1])) &&
                       value[i - 1] != '-' && value[i - 1] != '_')) {
          idx = i;
          break;
        }
      }
    }
    if (idx == std::string_view::npos) {
      out.append(value.substr(pos));
      break;
    }
    out.append(value.substr(pos, idx - pos));

    // Находим парную закрывающую ')'.
    size_t i = idx + 4;
    int parens = 1;
    while (i < n && parens > 0) {
      if (value[i] == '(') ++parens;
      else if (value[i] == ')') --parens;
      ++i;
    }
    if (parens != 0) return std::nullopt;
    std::string_view inner = value.substr(idx + 4, i - 1 - (idx + 4));
    pos = i;

    // Разделяем имя переменной и необязательный fallback по первой запятой верхнего уровня.
    auto parts = cssparser::SplitTopLevel(inner, ',');
    if (parts.empty()) return std::nullopt;
    std::string varName = Trim(parts[0]);
    if (varName.size() < 2 || varName[0] != '-' || varName[1] != '-') {
      return std::nullopt;
    }
    std::optional<std::string> fallback;
    if (parts.size() >= 2) {
      std::string fb;
      for (size_t k = 1; k < parts.size(); ++k) {
        if (k > 1) fb.push_back(',');
        fb.append(parts[k]);
      }
      fallback = Trim(fb);
    }

    auto it = custom_props.find(varName);
    if (it != custom_props.end()) {
      if (visiting.count(varName) > 0) {
        // Цикл зависимостей -> значение guaranteed-invalid (CSS Variables L1 §3).
        return std::nullopt;
      }
      visiting.insert(varName);
      auto resolved = SubstituteImpl(it->second, custom_props, visiting,
                                     depth + 1, max_depth);
      visiting.erase(varName);
      if (resolved.has_value()) {
        out.append(*resolved);
        continue;
      }
    }

    if (fallback.has_value()) {
      auto resolvedFb =
          SubstituteImpl(*fallback, custom_props, visiting, depth + 1, max_depth);
      if (!resolvedFb.has_value()) return std::nullopt;
      out.append(*resolvedFb);
    } else {
      return std::nullopt;
    }
  }
  return out;
}

}  // namespace

std::optional<std::string> substitute_custom_properties(
    std::string_view value,
    const std::unordered_map<std::string, std::string>& custom_props,
    int max_depth) {
  std::unordered_set<std::string> visiting;
  return SubstituteImpl(value, custom_props, visiting, 0, max_depth);
}

void resolve_custom_properties_map(
    std::unordered_map<std::string, std::string>& custom_props) {
  std::unordered_map<std::string, std::string> resolved;
  for (const auto& [k, v] : custom_props) {
    std::unordered_set<std::string> visiting{k};
    auto res = SubstituteImpl(v, custom_props, visiting, 0, 32);
    if (res.has_value()) {
      resolved.emplace(k, std::move(*res));
    }
    // Циклические свойства отбрасываются как guaranteed-invalid.
  }
  custom_props = std::move(resolved);
}

//-----------------------------------------------------------------------------
// Применение вычисленных свойств к ComputedValues
//-----------------------------------------------------------------------------

void apply_property_to_computed(
    std::string_view prop_name, std::string_view raw_value,
    values::computed::ComputedValues& out,
    const values::computed::ComputedValues* parent,
    float root_font_size, float viewport_width, float viewport_height) {
  std::string name = ToLower(Trim(prop_name));
  std::string val = Trim(raw_value);
  if (val.empty()) return;

  // Подстановка var(...) если присутствует.
  if (val.find("var(") != std::string::npos ||
      val.find("VAR(") != std::string::npos) {
    auto sub = substitute_custom_properties(val, out.custom_properties);
    if (!sub.has_value()) return;  // invalid at computed-value time
    val = Trim(*sub);
  }

  // Обработка CSS-wide keywords (inherit, initial, unset).
  auto pid = property_from_name(name);
  if (auto kw = parse_css_wide_keyword(val)) {
    bool doInherit = (*kw == CSSWideKeyword::Inherit) ||
                     (*kw == CSSWideKeyword::Unset && pid && is_inherited(*pid));
    if (doInherit && parent) {
      auto it = parent->raw_computed.find(name);
      if (it != parent->raw_computed.end()) {
        val = it->second;
      } else if (pid) {
        val = initial_value(*pid);
      }
    } else if (pid) {
      val = initial_value(*pid);
    }
  }

  out.raw_computed[name] = val;
  std::string lv = ToLower(val);

  using namespace values::specified;

  // Типографика
  if (name == "font-size") {
    float parentFs = parent ? parent->font_size : 16.0f;
    if (lv == "xx-small") out.font_size = 9.0f;
    else if (lv == "x-small") out.font_size = 10.0f;
    else if (lv == "small") out.font_size = 13.0f;
    else if (lv == "medium") out.font_size = 16.0f;
    else if (lv == "large") out.font_size = 18.0f;
    else if (lv == "x-large") out.font_size = 24.0f;
    else if (lv == "xx-large") out.font_size = 32.0f;
    else if (lv == "larger") out.font_size = parentFs * 1.2f;
    else if (lv == "smaller") out.font_size = parentFs / 1.2f;
    else {
      out.font_size = std::max(
          1.0f, ParseLengthPxOrCalc(lv, parentFs, root_font_size,
                                    viewport_width, viewport_height, parentFs));
    }
    if (out.line_height_normal) out.line_height = out.font_size * 1.2f;
    return;
  }
  if (name == "font-weight") {
    if (lv == "normal") out.font_weight = 400.0f;
    else if (lv == "bold") out.font_weight = 700.0f;
    else if (lv == "bolder") out.font_weight = std::min(900.0f, (parent ? parent->font_weight : 400.0f) + 200.0f);
    else if (lv == "lighter") out.font_weight = std::max(100.0f, (parent ? parent->font_weight : 400.0f) - 200.0f);
    else out.font_weight = std::clamp(std::strtof(lv.c_str(), nullptr), 1.0f, 1000.0f);
    return;
  }
  if (name == "font-style") {
    if (lv == "italic") out.font_style = FontStyle::Italic;
    else if (lv.rfind("oblique", 0) == 0) out.font_style = FontStyle::Oblique;
    else out.font_style = FontStyle::Normal;
    return;
  }
  if (name == "font-family") {
    out.font_family = val;
    return;
  }
  if (name == "line-height") {
    if (lv == "normal") {
      out.line_height_normal = true;
      out.line_height = out.font_size * 1.2f;
    } else {
      out.line_height_normal = false;
      auto d = parse_dim(lv);
      if (d.ok) {
        out.line_height = dim_to_px(d, out.font_size, root_font_size,
                                    viewport_width, viewport_height, out.font_size);
      } else {
        float factor = std::strtof(lv.c_str(), nullptr);
        if (factor > 0.0f) out.line_height = factor * out.font_size;
      }
    }
    return;
  }

  // Цвета и фон
  if (name == "color") {
    if (auto c = color::parse_css_color(lv)) out.color = *c;
    return;
  }
  if (name == "background-color") {
    if (lv == "currentcolor") out.background_color = out.color;
    else if (auto c = color::parse_css_color(lv)) out.background_color = *c;
    return;
  }
  if (name == "background-image") {
    out.background_image = val;
    return;
  }
  if (name == "opacity") {
    out.opacity = std::clamp(std::strtof(lv.c_str(), nullptr), 0.0f, 1.0f);
    return;
  }

  // Display / Position / Float / Clear / Overflow / Visibility / Box-Sizing
  if (name == "display") {
    if (lv == "none") out.display = Display::None;
    else if (lv == "block") out.display = Display::Block;
    else if (lv == "inline") out.display = Display::Inline;
    else if (lv == "inline-block") out.display = Display::InlineBlock;
    else if (lv == "flex") out.display = Display::Flex;
    else if (lv == "inline-flex") out.display = Display::InlineFlex;
    else if (lv == "grid") out.display = Display::Grid;
    else if (lv == "inline-grid") out.display = Display::InlineGrid;
    else if (lv == "table") out.display = Display::Table;
    else if (lv == "table-row-group") out.display = Display::TableRowGroup;
    else if (lv == "table-header-group") out.display = Display::TableHeaderGroup;
    else if (lv == "table-footer-group") out.display = Display::TableFooterGroup;
    else if (lv == "table-row") out.display = Display::TableRow;
    else if (lv == "table-cell") out.display = Display::TableCell;
    else if (lv == "list-item") out.display = Display::ListItem;
    else if (lv == "contents") out.display = Display::Contents;
    return;
  }
  if (name == "position") {
    if (lv == "relative") out.position = Position::Relative;
    else if (lv == "absolute") out.position = Position::Absolute;
    else if (lv == "fixed") out.position = Position::Fixed;
    else if (lv == "sticky") out.position = Position::Sticky;
    else out.position = Position::Static;
    return;
  }
  if (name == "float") {
    if (lv == "left") out.float_val = Float::Left;
    else if (lv == "right") out.float_val = Float::Right;
    else out.float_val = Float::None;
    return;
  }
  if (name == "clear") {
    if (lv == "left") out.clear_val = Clear::Left;
    else if (lv == "right") out.clear_val = Clear::Right;
    else if (lv == "both") out.clear_val = Clear::Both;
    else out.clear_val = Clear::None;
    return;
  }
  if (name == "overflow-x" || name == "overflow-y") {
    Overflow ov = Overflow::Visible;
    if (lv == "hidden") ov = Overflow::Hidden;
    else if (lv == "scroll") ov = Overflow::Scroll;
    else if (lv == "auto") ov = Overflow::Auto;
    else if (lv == "clip") ov = Overflow::Clip;
    if (name == "overflow-x") out.overflow_x = ov;
    else out.overflow_y = ov;
    return;
  }
  if (name == "visibility") {
    if (lv == "hidden") out.visibility = Visibility::Hidden;
    else if (lv == "collapse") out.visibility = Visibility::Collapse;
    else out.visibility = Visibility::Visible;
    return;
  }
  if (name == "box-sizing") {
    out.box_sizing =
        (lv == "border-box") ? BoxSizing::BorderBox : BoxSizing::ContentBox;
    return;
  }

  // Размеры и отступы
  if (name == "width") {
    out.width = ParseLengthPercentage(lv, out.font_size, root_font_size,
                                      viewport_width, viewport_height);
    return;
  }
  if (name == "height") {
    out.height = ParseLengthPercentage(lv, out.font_size, root_font_size,
                                       viewport_width, viewport_height);
    return;
  }
  if (name == "min-width") {
    out.min_width = ParseLengthPercentage(lv, out.font_size, root_font_size,
                                          viewport_width, viewport_height);
    return;
  }
  if (name == "min-height") {
    out.min_height = ParseLengthPercentage(lv, out.font_size, root_font_size,
                                           viewport_width, viewport_height);
    return;
  }
  if (name == "max-width") {
    if (lv == "none") out.max_width.reset();
    else out.max_width = ParseLengthPercentage(lv, out.font_size, root_font_size,
                                               viewport_width, viewport_height);
    return;
  }
  if (name == "max-height") {
    if (lv == "none") out.max_height.reset();
    else out.max_height = ParseLengthPercentage(lv, out.font_size, root_font_size,
                                                viewport_width, viewport_height);
    return;
  }

  auto pxVal = [&]() {
    return ParseLengthPxOrCalc(lv, out.font_size, root_font_size,
                               viewport_width, viewport_height);
  };

  if (name == "margin-top") { out.margin.top = (lv == "auto") ? 0.0f : pxVal(); return; }
  if (name == "margin-right") {
    out.margin_right_auto = (lv == "auto");
    out.margin.right = out.margin_right_auto ? 0.0f : pxVal();
    return;
  }
  if (name == "margin-bottom") { out.margin.bottom = (lv == "auto") ? 0.0f : pxVal(); return; }
  if (name == "margin-left") {
    out.margin_left_auto = (lv == "auto");
    out.margin.left = out.margin_left_auto ? 0.0f : pxVal();
    return;
  }
  if (name == "padding-top") { out.padding.top = std::max(0.0f, pxVal()); return; }
  if (name == "padding-right") { out.padding.right = std::max(0.0f, pxVal()); return; }
  if (name == "padding-bottom") { out.padding.bottom = std::max(0.0f, pxVal()); return; }
  if (name == "padding-left") { out.padding.left = std::max(0.0f, pxVal()); return; }

  if (name == "top") { if (lv == "auto") out.top.reset(); else out.top = pxVal(); return; }
  if (name == "right") { if (lv == "auto") out.right.reset(); else out.right = pxVal(); return; }
  if (name == "bottom") { if (lv == "auto") out.bottom.reset(); else out.bottom = pxVal(); return; }
  if (name == "left") { if (lv == "auto") out.left.reset(); else out.left = pxVal(); return; }
  if (name == "z-index") {
    if (lv == "auto") out.z_index.reset();
    else out.z_index = static_cast<int32_t>(std::strtol(lv.c_str(), nullptr, 10));
    return;
  }

  // Границы и скругления
  auto applyBorderSide = [&](values::computed::BorderSide& side,
                             std::string_view suffix) {
    if (suffix == "width") {
      side.width = ParseBorderWidthPx(lv, out.font_size, root_font_size,
                                      viewport_width, viewport_height);
    } else if (suffix == "style") {
      side.style = ParseBorderStyle(lv);
      if (side.style == BorderStyle::None || side.style == BorderStyle::Hidden) {
        side.width = 0.0f;
      }
    } else if (suffix == "color") {
      if (lv == "currentcolor") {
        side.use_current_color = true;
        side.color = out.color;
      } else if (auto c = color::parse_css_color(lv)) {
        side.use_current_color = false;
        side.color = *c;
      }
    }
  };
  if (name.rfind("border-top-", 0) == 0) { applyBorderSide(out.border_top, name.substr(11)); return; }
  if (name.rfind("border-right-", 0) == 0) { applyBorderSide(out.border_right, name.substr(13)); return; }
  if (name.rfind("border-bottom-", 0) == 0) { applyBorderSide(out.border_bottom, name.substr(14)); return; }
  if (name.rfind("border-left-", 0) == 0) { applyBorderSide(out.border_left, name.substr(12)); return; }

  if (name == "border-top-left-radius") { out.border_radius[0] = std::max(0.0f, pxVal()); return; }
  if (name == "border-top-right-radius") { out.border_radius[1] = std::max(0.0f, pxVal()); return; }
  if (name == "border-bottom-right-radius") { out.border_radius[2] = std::max(0.0f, pxVal()); return; }
  if (name == "border-bottom-left-radius") { out.border_radius[3] = std::max(0.0f, pxVal()); return; }

  // Текст
  if (name == "text-align") {
    if (lv == "left") out.text_align = TextAlign::Left;
    else if (lv == "right") out.text_align = TextAlign::Right;
    else if (lv == "center") out.text_align = TextAlign::Center;
    else if (lv == "justify") out.text_align = TextAlign::Justify;
    else if (lv == "end") out.text_align = TextAlign::End;
    else out.text_align = TextAlign::Start;
    return;
  }
  if (name == "white-space") {
    if (lv == "nowrap") out.white_space = WhiteSpace::NoWrap;
    else if (lv == "pre") out.white_space = WhiteSpace::Pre;
    else if (lv == "pre-wrap") out.white_space = WhiteSpace::PreWrap;
    else if (lv == "pre-line") out.white_space = WhiteSpace::PreLine;
    else out.white_space = WhiteSpace::Normal;
    return;
  }
  if (name == "text-decoration-line") {
    out.text_decoration_underline = (lv.find("underline") != std::string::npos);
    out.text_decoration_line_through = (lv.find("line-through") != std::string::npos);
    return;
  }
  if (name == "direction") {
    out.writing_mode.direction = (lv == "rtl") ? TextDirection::Rtl : TextDirection::Ltr;
    return;
  }
  if (name == "writing-mode") {
    if (lv == "vertical-rl") out.writing_mode.writing_mode = WritingMode::VerticalRl;
    else if (lv == "vertical-lr") out.writing_mode.writing_mode = WritingMode::VerticalLr;
    else out.writing_mode.writing_mode = WritingMode::HorizontalTb;
    return;
  }

  // Flexbox
  if (name == "flex-direction") {
    if (lv == "row-reverse") out.flex_direction = FlexDirection::RowReverse;
    else if (lv == "column") out.flex_direction = FlexDirection::Column;
    else if (lv == "column-reverse") out.flex_direction = FlexDirection::ColumnReverse;
    else out.flex_direction = FlexDirection::Row;
    return;
  }
  if (name == "flex-wrap") {
    if (lv == "wrap") out.flex_wrap = FlexWrap::Wrap;
    else if (lv == "wrap-reverse") out.flex_wrap = FlexWrap::WrapReverse;
    else out.flex_wrap = FlexWrap::NoWrap;
    return;
  }
  if (name == "justify-content") {
    if (lv == "flex-end" || lv == "end") out.justify_content = JustifyContent::FlexEnd;
    else if (lv == "center") out.justify_content = JustifyContent::Center;
    else if (lv == "space-between") out.justify_content = JustifyContent::SpaceBetween;
    else if (lv == "space-around") out.justify_content = JustifyContent::SpaceAround;
    else if (lv == "space-evenly") out.justify_content = JustifyContent::SpaceEvenly;
    else out.justify_content = JustifyContent::FlexStart;
    return;
  }
  if (name == "align-items" || name == "align-self") {
    AlignItems ai = AlignItems::Stretch;
    if (lv == "flex-start" || lv == "start") ai = AlignItems::FlexStart;
    else if (lv == "flex-end" || lv == "end") ai = AlignItems::FlexEnd;
    else if (lv == "center") ai = AlignItems::Center;
    else if (lv == "baseline") ai = AlignItems::Baseline;
    if (name == "align-items") out.align_items = ai;
    else if (lv == "auto") out.align_self.reset();
    else out.align_self = ai;
    return;
  }
  if (name == "align-content") {
    if (lv == "flex-start" || lv == "start") out.align_content = AlignContent::FlexStart;
    else if (lv == "flex-end" || lv == "end") out.align_content = AlignContent::FlexEnd;
    else if (lv == "center") out.align_content = AlignContent::Center;
    else if (lv == "space-between") out.align_content = AlignContent::SpaceBetween;
    else if (lv == "space-around") out.align_content = AlignContent::SpaceAround;
    else if (lv == "space-evenly") out.align_content = AlignContent::SpaceEvenly;
    else out.align_content = AlignContent::Stretch;
    return;
  }
  if (name == "list-style-type") {
    out.list_style_type = lv;
    return;
  }
  auto parseTimeSec = [](std::string_view s) -> float {
    std::string t = ToLower(Trim(s));
    float v = std::strtof(t.c_str(), nullptr);
    if (t.size() >= 2 && t.substr(t.size() - 2) == "ms") return v * 0.001f;
    return v;
  };
  if (name == "animation-name") { out.animation_name = Trim(val); return; }
  if (name == "animation-duration") { out.animation_duration_s = std::max(0.0f, parseTimeSec(lv)); return; }
  if (name == "animation-delay") { out.animation_delay_s = parseTimeSec(lv); return; }
  if (name == "animation-timing-function") { out.animation_timing_function = lv; return; }
  if (name == "animation-iteration-count") {
    out.animation_iteration_count =
        (lv == "infinite") ? -1.0f : std::max(0.0f, std::strtof(lv.c_str(), nullptr));
    return;
  }
  if (name == "flex-grow") {
    out.flex_grow = std::max(0.0f, std::strtof(lv.c_str(), nullptr));
    return;
  }
  if (name == "flex-shrink") {
    out.flex_shrink = std::max(0.0f, std::strtof(lv.c_str(), nullptr));
    return;
  }
  if (name == "flex-basis") {
    out.flex_basis = ParseLengthPercentage(lv, out.font_size, root_font_size,
                                           viewport_width, viewport_height);
    return;
  }
  if (name == "order") {
    out.order = static_cast<int32_t>(std::strtol(lv.c_str(), nullptr, 10));
    return;
  }
  if (name == "row-gap") { out.row_gap = std::max(0.0f, pxVal()); return; }
  if (name == "column-gap") { out.column_gap = std::max(0.0f, pxVal()); return; }

  // Grid template columns/rows (поддержка repeat(N, track), fr, px, %, auto).
  if (name == "grid-template-columns" || name == "grid-template-rows") {
    std::vector<values::computed::GridTrack> tracks;
    if (lv != "none") {
      auto parseOne = [&](std::string_view t) {
        std::string lt = ToLower(Trim(t));
        values::computed::GridTrack gt;
        if (lt.rfind("minmax(", 0) == 0 && lt.back() == ')') {
          std::string inner = lt.substr(7, lt.size() - 8);
          auto parts = cssparser::SplitTopLevel(inner, ',');
          if (parts.size() == 2) {
            gt.kind = values::computed::GridTrack::Kind::MinMax;
            gt.min_px = ParseLengthPxOrCalc(parts[0], out.font_size, root_font_size,
                                            viewport_width, viewport_height);
            std::string mx = ToLower(Trim(parts[1]));
            if (mx.size() > 2 && mx.substr(mx.size() - 2) == "fr") {
              gt.max_val = std::max(0.0f, std::strtof(mx.c_str(), nullptr));
            } else {
              gt.max_val = 1.0f;
            }
          }
        } else if (lt == "auto") {
          gt.kind = values::computed::GridTrack::Kind::Auto;
        } else if (lt.size() > 2 && lt.substr(lt.size() - 2) == "fr") {
          gt.kind = values::computed::GridTrack::Kind::Fr;
          gt.value = std::max(0.0f, std::strtof(lt.c_str(), nullptr));
        } else {
          auto d = parse_dim(lt);
          if (d.ok && d.is_percentage) {
            gt.kind = values::computed::GridTrack::Kind::Percent;
            gt.value = d.value;
          } else if (d.ok) {
            gt.kind = values::computed::GridTrack::Kind::Px;
            gt.value = dim_to_px(d, out.font_size, root_font_size,
                                 viewport_width, viewport_height);
          }
        }
        tracks.push_back(gt);
      };
      for (const auto& tok : SplitWhitespaceTopLevel(lv)) {
        if (tok.rfind("repeat(", 0) == 0 && tok.back() == ')') {
          std::string inner = tok.substr(7, tok.size() - 8);
          auto parts = cssparser::SplitTopLevel(inner, ',');
          if (parts.size() == 2) {
            int count = static_cast<int>(std::strtol(Trim(parts[0]).c_str(), nullptr, 10));
            count = std::clamp(count, 0, 128);
            auto subToks = SplitWhitespaceTopLevel(parts[1]);
            for (int r = 0; r < count; ++r) {
              for (const auto& st : subToks) parseOne(st);
            }
          }
        } else {
          parseOne(tok);
        }
      }
    }
    if (name == "grid-template-columns") out.grid_template_columns = std::move(tracks);
    else out.grid_template_rows = std::move(tracks);
    return;
  }

  // grid-column / grid-row ("1 / 3", "span 2", "2 / span 2", "1 / -1")
  if (name == "grid-column" || name == "grid-row") {
    int32_t startLine = 0, endLine = 0, spanCount = 0;
    if (lv != "auto") {
      auto parsePart = [](std::string_view part, int32_t& lineOut, int32_t& spanOut) {
        std::string p = ToLower(Trim(part));
        if (p.rfind("span", 0) == 0) {
          std::string rest = Trim(std::string_view(p).substr(4));
          int32_t n = static_cast<int32_t>(std::strtol(rest.c_str(), nullptr, 10));
          spanOut = std::max<int32_t>(1, n);
        } else if (p != "auto" && !p.empty()) {
          lineOut = static_cast<int32_t>(std::strtol(p.c_str(), nullptr, 10));
        }
      };
      auto parts = cssparser::SplitTopLevel(lv, '/');
      if (!parts.empty()) {
        parsePart(parts[0], startLine, spanCount);
      }
      if (parts.size() >= 2) {
        int32_t secondSpan = 0;
        parsePart(parts[1], endLine, secondSpan);
        if (secondSpan > 0) spanCount = secondSpan;
      }
    }
    if (name == "grid-column") {
      out.grid_column_start = startLine;
      out.grid_column_end = endLine;
      out.grid_column_span = spanCount;
    } else {
      out.grid_row_start = startLine;
      out.grid_row_end = endLine;
      out.grid_row_span = spanCount;
    }
    return;
  }

  // box-shadow
  if (name == "box-shadow") {
    out.box_shadows.clear();
    if (lv == "none") return;
    for (const auto& part : cssparser::SplitTopLevel(val, ',')) {
      values::computed::BoxShadow sh;
      std::vector<float> nums;
      for (const auto& t : SplitWhitespaceTopLevel(part)) {
        std::string lt = ToLower(t);
        if (lt == "inset") {
          sh.inset = true;
        } else if (auto c = color::parse_css_color(lt)) {
          sh.color = *c;
        } else if (auto d = parse_dim(lt); d.ok) {
          nums.push_back(dim_to_px(d, out.font_size, root_font_size,
                                   viewport_width, viewport_height));
        }
      }
      if (nums.size() >= 2) {
        sh.offset_x = nums[0];
        sh.offset_y = nums[1];
        if (nums.size() >= 3) sh.blur_radius = std::max(0.0f, nums[2]);
        if (nums.size() >= 4) sh.spread_radius = nums[3];
        out.box_shadows.push_back(sh);
      }
    }
    return;
  }

  // transform (translate / scale / rotate)
  if (name == "transform") {
    out.transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    out.has_transform = false;
    if (lv == "none") return;
    for (const auto& tok : SplitWhitespaceTopLevel(lv)) {
      size_t lp = tok.find('(');
      if (lp == std::string::npos || tok.back() != ')') continue;
      std::string fn = tok.substr(0, lp);
      std::string inner = tok.substr(lp + 1, tok.size() - lp - 2);
      auto args = cssparser::SplitTopLevel(inner, ',');
      if (fn == "translate" && !args.empty()) {
        float tx = ParseLengthPxOrCalc(args[0], out.font_size, root_font_size,
                                       viewport_width, viewport_height);
        float ty = args.size() >= 2
                       ? ParseLengthPxOrCalc(args[1], out.font_size, root_font_size,
                                             viewport_width, viewport_height)
                       : 0.0f;
        out.transform = values::animated::multiply_matrices(
            out.transform, values::animated::ComputedTransformOp::translate(tx, ty).m);
        out.has_transform = true;
      } else if (fn == "translatex" && !args.empty()) {
        float tx = ParseLengthPxOrCalc(args[0], out.font_size, root_font_size,
                                       viewport_width, viewport_height);
        out.transform = values::animated::multiply_matrices(
            out.transform, values::animated::ComputedTransformOp::translate(tx, 0.0f).m);
        out.has_transform = true;
      } else if (fn == "translatey" && !args.empty()) {
        float ty = ParseLengthPxOrCalc(args[0], out.font_size, root_font_size,
                                       viewport_width, viewport_height);
        out.transform = values::animated::multiply_matrices(
            out.transform, values::animated::ComputedTransformOp::translate(0.0f, ty).m);
        out.has_transform = true;
      } else if (fn == "scale" && !args.empty()) {
        float sx = std::strtof(Trim(args[0]).c_str(), nullptr);
        float sy = args.size() >= 2 ? std::strtof(Trim(args[1]).c_str(), nullptr) : sx;
        out.transform = values::animated::multiply_matrices(
            out.transform, values::animated::ComputedTransformOp::scale(sx, sy).m);
        out.has_transform = true;
      } else if (fn == "scalex" && !args.empty()) {
        float sx = std::strtof(Trim(args[0]).c_str(), nullptr);
        out.transform = values::animated::multiply_matrices(
            out.transform, values::animated::ComputedTransformOp::scale(sx, 1.0f).m);
        out.has_transform = true;
      } else if (fn == "scaley" && !args.empty()) {
        float sy = std::strtof(Trim(args[0]).c_str(), nullptr);
        out.transform = values::animated::multiply_matrices(
            out.transform, values::animated::ComputedTransformOp::scale(1.0f, sy).m);
        out.has_transform = true;
      } else if (fn == "rotate" && !args.empty()) {
        std::string a = Trim(args[0]);
        float deg = std::strtof(a.c_str(), nullptr);
        float rad = deg * (3.14159265358979323846f / 180.0f);
        if (a.find("rad") != std::string::npos && a.find("grad") == std::string::npos) {
          rad = deg;
        }
        out.transform = values::animated::multiply_matrices(
            out.transform, values::animated::ComputedTransformOp::rotate_z(rad).m);
        out.has_transform = true;
      } else if ((fn == "skew" || fn == "skewx" || fn == "skewy") && !args.empty()) {
        auto toRad = [](std::string_view s) {
          std::string a = Trim(s);
          float deg = std::strtof(a.c_str(), nullptr);
          if (a.find("rad") != std::string::npos && a.find("grad") == std::string::npos) {
            return deg;
          }
          return deg * (3.14159265358979323846f / 180.0f);
        };
        float rx = (fn == "skewy") ? 0.0f : toRad(args[0]);
        float ry = (fn == "skewy") ? toRad(args[0])
                                   : (fn == "skew" && args.size() >= 2 ? toRad(args[1]) : 0.0f);
        out.transform = values::animated::multiply_matrices(
            out.transform, values::animated::ComputedTransformOp::skew(rx, ry).m);
        out.has_transform = true;
      } else if (fn == "matrix" && args.size() >= 6) {
        float ma = std::strtof(Trim(args[0]).c_str(), nullptr);
        float mb = std::strtof(Trim(args[1]).c_str(), nullptr);
        float mc = std::strtof(Trim(args[2]).c_str(), nullptr);
        float md = std::strtof(Trim(args[3]).c_str(), nullptr);
        float me = std::strtof(Trim(args[4]).c_str(), nullptr);
        float mf = std::strtof(Trim(args[5]).c_str(), nullptr);
        out.transform = values::animated::multiply_matrices(
            out.transform,
            values::animated::ComputedTransformOp::matrix2d(ma, mb, mc, md, me, mf).m);
        out.has_transform = true;
      }
    }
    return;
  }

  // Сгенерированный контент (::before / ::after) и CSS Counters
  if (name == "content") {
    if (lv == "none" || lv == "normal" || val.empty()) {
      out.has_content = false;
      out.content.clear();
    } else {
      out.has_content = true;
      out.content = val;
    }
    return;
  }
  if (name == "counter-reset") {
    out.counter_reset = (lv == "none") ? "" : val;
    return;
  }
  if (name == "counter-increment") {
    out.counter_increment = (lv == "none") ? "" : val;
    return;
  }
  if (name == "filter") {
    out.filter = (lv == "none") ? "" : lv;
    return;
  }
  if (name == "mix-blend-mode") {
    out.mix_blend_mode = (lv == "normal") ? "" : lv;
    return;
  }
  if (name == "text-overflow") {
    out.text_overflow = lv;
    return;
  }
  if (name == "aspect-ratio") {
    if (lv == "auto" || lv.empty()) {
      out.aspect_ratio = 0.0f;
    } else if (auto slash = lv.find('/'); slash != std::string::npos) {
      float num = std::strtof(Trim(lv.substr(0, slash)).c_str(), nullptr);
      float den = std::strtof(Trim(lv.substr(slash + 1)).c_str(), nullptr);
      out.aspect_ratio = (num > 0.0f && den > 0.0f) ? (num / den) : 0.0f;
    } else {
      float r = std::strtof(lv.c_str(), nullptr);
      out.aspect_ratio = (r > 0.0f) ? r : 0.0f;
    }
    return;
  }
  auto parseCssTimeSec = [](std::string_view s) -> float {
    std::string t = ToLower(Trim(s));
    if (t.size() >= 2 && t.substr(t.size() - 2) == "ms") {
      return std::strtof(t.c_str(), nullptr) * 0.001f;
    }
    return std::strtof(t.c_str(), nullptr);
  };
  if (name == "transition-property") {
    out.transition_property = lv.empty() ? "all" : lv;
    return;
  }
  if (name == "transition-duration") {
    out.transition_duration_s = std::max(0.0f, parseCssTimeSec(lv));
    return;
  }
  if (name == "transition-delay") {
    out.transition_delay_s = parseCssTimeSec(lv);
    return;
  }
  if (name == "transition-timing-function") {
    out.transition_timing_function = lv.empty() ? "ease" : lv;
    return;
  }
  if (name == "container-type") {
    out.container_type = lv.empty() ? "normal" : lv;
    return;
  }
  if (name == "container-name") {
    out.container_name = (lv == "none") ? "" : lv;
    return;
  }
  if (name == "clip-path") {
    out.clip_path = (lv == "none") ? "" : lv;
    return;
  }
}

}  // namespace style::properties

namespace style::values::specified {

float ResolveCalcLengthPx(std::string_view expr, float containing_px,
                          float font_size, float root_font_size,
                          float vw_px, float vh_px) {
  auto res = style::values::generics::calc::evaluate_calc_px(
      expr, containing_px, font_size, root_font_size, vw_px, vh_px);
  return res.value_or(0.0f);
}

}  // namespace style::values::specified

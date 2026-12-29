/* MPL 2.0 - style/properties
 *
 * Реестр свойств CSS, раскрытие шортхэндов, пользовательские переменные (--* / var()),
 * каскад и вычисление ComputedValues (перевод servo/components/style/properties/ и
 * custom_properties.rs).
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "style/values/computed/types.hpp"

namespace style::properties {

enum class PropertyId : uint16_t {
  width = 0,
  min_width,
  max_width,
  height,
  min_height,
  max_height,
  margin,
  margin_top,
  margin_right,
  margin_bottom,
  margin_left,
  padding,
  padding_top,
  padding_right,
  padding_bottom,
  padding_left,
  border,
  border_top,
  border_right,
  border_bottom,
  border_left,
  border_width,
  border_top_width,
  border_right_width,
  border_bottom_width,
  border_left_width,
  border_style,
  border_top_style,
  border_right_style,
  border_bottom_style,
  border_left_style,
  border_color,
  border_top_color,
  border_right_color,
  border_bottom_color,
  border_left_color,
  border_radius,
  border_top_left_radius,
  border_top_right_radius,
  border_bottom_right_radius,
  border_bottom_left_radius,
  display,
  position,
  top,
  right,
  bottom,
  left,
  inset,
  z_index,
  float_prop,
  clear,
  overflow,
  overflow_x,
  overflow_y,
  visibility,
  opacity,
  box_sizing,
  box_shadow,
  color,
  background,
  background_color,
  background_image,
  background_position,
  background_size,
  background_repeat,
  font,
  font_size,
  font_weight,
  font_style,
  font_family,
  line_height,
  text_align,
  text_decoration,
  text_decoration_line,
  text_decoration_color,
  text_decoration_style,
  text_transform,
  text_indent,
  letter_spacing,
  word_spacing,
  white_space,
  direction,
  writing_mode,
  flex,
  flex_direction,
  flex_wrap,
  flex_flow,
  flex_grow,
  flex_shrink,
  flex_basis,
  justify_content,
  align_items,
  align_self,
  align_content,
  order,
  gap,
  row_gap,
  column_gap,
  grid_template_columns,
  grid_template_rows,
  grid_column,
  grid_row,
  transform,
  outline,
  outline_width,
  outline_style,
  outline_color,
  transition,
  transition_property,
  transition_duration,
  transition_timing_function,
  transition_delay,
  animation,
  animation_name,
  animation_duration,
  animation_timing_function,
  animation_delay,
  animation_iteration_count,
  cursor,
  pointer_events,
  user_select,
  list_style_type,
  content,
  counter_reset,
  counter_increment,
  vertical_align,
  table_layout,
  border_collapse,
  border_spacing,
  filter,
  mix_blend_mode,
  text_overflow,
  aspect_ratio,
  container,
  container_type,
  container_name,
  clip_path,
  COUNT,
};

enum class PropertyType : uint8_t {
  Longhand = 0,
  Shorthand,
  Custom,
};

enum class CSSWideKeyword : uint8_t {
  Inherit = 0,
  Initial,
  Unset,
  Revert,
  RevertLayer,
};

struct PropertyDeclaration {
  std::string name;
  std::string value;
  bool important{false};
  std::optional<PropertyId> id;

  bool is_custom() const noexcept {
    return name.size() >= 2 && name[0] == '-' && name[1] == '-';
  }
};

class PropertyDeclarationBlock {
 public:
  void add(std::string name, std::string value, bool important = false);
  const std::vector<PropertyDeclaration>& declarations() const noexcept {
    return mDecls;
  }
  bool empty() const noexcept { return mDecls.empty(); }
  size_t size() const noexcept { return mDecls.size(); }

  static PropertyDeclarationBlock parse(std::string_view css_text);

 private:
  std::vector<PropertyDeclaration> mDecls;
};

// Метаданные свойств CSS.
const char* property_name(PropertyId id) noexcept;
const char* initial_value(PropertyId id) noexcept;
bool is_inherited(PropertyId id) noexcept;
PropertyType property_type(PropertyId id) noexcept;
std::optional<PropertyId> property_from_name(std::string_view name);
std::optional<CSSWideKeyword> parse_css_wide_keyword(std::string_view value);
std::vector<std::string> get_shorthand_longhands(std::string_view shorthand);

// Раскрытие шортхэнда (margin, padding, border, flex, background, font, gap, overflow и др.).
std::vector<std::pair<std::string, std::string>> expand_shorthand(
    std::string_view name, std::string_view value);

// Подстановка CSS Custom Properties var(--foo, fallback) с защитой от циклов.
std::optional<std::string> substitute_custom_properties(
    std::string_view value,
    const std::unordered_map<std::string, std::string>& custom_props,
    int max_depth = 32);

// Разрешение графа пользовательских переменных (обнаружение циклов по CSS Variables L1).
void resolve_custom_properties_map(
    std::unordered_map<std::string, std::string>& custom_props);

// Применение одного длинного CSS-свойства к ComputedValues.
void apply_property_to_computed(
    std::string_view prop_name,
    std::string_view raw_value,
    values::computed::ComputedValues& out,
    const values::computed::ComputedValues* parent,
    float root_font_size = 16.0f,
    float viewport_width = 1280.0f,
    float viewport_height = 720.0f);

}  // namespace style::properties

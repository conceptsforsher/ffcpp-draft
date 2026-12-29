/* MPL 2.0 - style/values/computed/types
 *
 * Вычисленные значения CSS-свойств элемента (аналог ComputedValues в Stylo),
 * используемые напрямую движком раскладки (src/layout) и WebRender.
 */
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "style/color/types.hpp"
#include "style/logical_geometry.hpp"
#include "style/values/specified/box.hpp"
#include "style/values/specified/font.hpp"
#include "style/values/specified/length.hpp"

namespace style::values::computed {

struct EdgeLengths {
  float top{0.0f};
  float right{0.0f};
  float bottom{0.0f};
  float left{0.0f};
};

struct BorderSide {
  float width{0.0f};
  specified::BorderStyle style{specified::BorderStyle::None};
  color::RGBAColor color{color::RGBAColor::black()};
  bool use_current_color{true};
};

struct BoxShadow {
  float offset_x{0.0f};
  float offset_y{0.0f};
  float blur_radius{0.0f};
  float spread_radius{0.0f};
  color::RGBAColor color{0.0f, 0.0f, 0.0f, 1.0f};
  bool inset{false};
};

struct GridTrack {
  enum class Kind : uint8_t { Auto, Px, Percent, Fr, MinMax };
  Kind kind{Kind::Auto};
  float value{0.0f};
  float min_px{0.0f};
  float max_val{0.0f};
};

struct ComputedValues {
  // Блочная модель и отображение
  specified::Display display{specified::Display::Inline};
  specified::Position position{specified::Position::Static};
  specified::Float float_val{specified::Float::None};
  specified::Clear clear_val{specified::Clear::None};
  specified::Overflow overflow_x{specified::Overflow::Visible};
  specified::Overflow overflow_y{specified::Overflow::Visible};
  specified::BoxSizing box_sizing{specified::BoxSizing::ContentBox};
  specified::Visibility visibility{specified::Visibility::Visible};
  ComputedWritingMode writing_mode{};

  // Размеры и ограничения
  specified::LengthPercentage width{specified::LengthPercentage::auto_()};
  specified::LengthPercentage height{specified::LengthPercentage::auto_()};
  specified::LengthPercentage min_width{specified::LengthPercentage::px(0.0f)};
  specified::LengthPercentage min_height{specified::LengthPercentage::px(0.0f)};
  std::optional<specified::LengthPercentage> max_width;
  std::optional<specified::LengthPercentage> max_height;
  float aspect_ratio{0.0f};  // > 0 означает width / height (CSS Sizing Level 4)

  // Отступы и позиционирование
  EdgeLengths margin{};
  bool margin_left_auto{false};
  bool margin_right_auto{false};
  EdgeLengths padding{};
  std::optional<float> top;
  std::optional<float> right;
  std::optional<float> bottom;
  std::optional<float> left;
  std::optional<int32_t> z_index;

  // Границы и скругления
  BorderSide border_top{};
  BorderSide border_right{};
  BorderSide border_bottom{};
  BorderSide border_left{};
  std::array<float, 4> border_radius{0.0f, 0.0f, 0.0f, 0.0f};  // TL, TR, BR, BL

  // Цвета, фон, прозрачность, тени, трансформации
  color::RGBAColor color{color::RGBAColor::black()};
  color::RGBAColor background_color{color::RGBAColor::transparent()};
  std::string background_image;
  float opacity{1.0f};
  std::string filter;          // CSS Filter Effects Level 1 (blur, grayscale, invert, sepia, brightness, contrast)
  std::string mix_blend_mode;  // CSS Compositing Level 1 (normal, multiply, screen, overlay, darken, lighten, difference)
  std::vector<BoxShadow> box_shadows;
  std::array<float, 16> transform{
      1, 0, 0, 0,
      0, 1, 0, 0,
      0, 0, 1, 0,
      0, 0, 0, 1,
  };
  bool has_transform{false};

  // Типографика (наследуемые свойства)
  float font_size{16.0f};
  float font_weight{400.0f};
  specified::FontStyle font_style{specified::FontStyle::Normal};
  std::string font_family{"sans-serif"};
  float line_height{19.2f};
  bool line_height_normal{true};
  specified::TextAlign text_align{specified::TextAlign::Start};
  specified::WhiteSpace white_space{specified::WhiteSpace::Normal};
  std::string text_overflow{"clip"};  // "clip" | "ellipsis"
  bool text_decoration_underline{false};
  bool text_decoration_line_through{false};
  float letter_spacing{0.0f};
  float word_spacing{0.0f};
  float text_indent{0.0f};

  // Flexbox
  specified::FlexDirection flex_direction{specified::FlexDirection::Row};
  specified::FlexWrap flex_wrap{specified::FlexWrap::NoWrap};
  specified::JustifyContent justify_content{specified::JustifyContent::FlexStart};
  specified::AlignItems align_items{specified::AlignItems::Stretch};
  specified::AlignContent align_content{specified::AlignContent::Stretch};
  std::optional<specified::AlignItems> align_self;
  float flex_grow{0.0f};
  float flex_shrink{1.0f};
  specified::LengthPercentage flex_basis{specified::LengthPercentage::auto_()};
  int32_t order{0};
  float row_gap{0.0f};
  float column_gap{0.0f};

  // Grid
  std::vector<GridTrack> grid_template_columns;
  std::vector<GridTrack> grid_template_rows;
  int32_t grid_column_start{0};
  int32_t grid_column_end{0};
  int32_t grid_column_span{0};
  int32_t grid_row_start{0};
  int32_t grid_row_end{0};
  int32_t grid_row_span{0};

  // Списки, CSS Transitions Level 1 и CSS Animations Level 1
  std::string list_style_type{"disc"};
  std::string transition_property{"all"};
  float transition_duration_s{0.0f};
  float transition_delay_s{0.0f};
  std::string transition_timing_function{"ease"};
  std::string animation_name{"none"};
  float animation_duration_s{0.0f};
  float animation_delay_s{0.0f};
  float animation_iteration_count{1.0f};  // < 0 означает infinite
  std::string animation_timing_function{"ease"};

  // CSS Containment Level 3 (@container) и CSS Masking (clip-path)
  std::string container_type{"normal"};  // "normal" | "inline-size" | "size"
  std::string container_name;
  std::string clip_path;                 // "inset(...)" | "circle(...)"

  // Сгенерированный контент псевдоэлементов (::before / ::after) и CSS Counters
  std::string content;
  bool has_content{false};
  std::string counter_reset;
  std::string counter_increment;

  // Пользовательские CSS-переменные (--*) и карта сырых вычисленных значений
  std::unordered_map<std::string, std::string> custom_properties;
  std::unordered_map<std::string, std::string> raw_computed;

  std::string get_raw(const std::string& prop_name,
                      const std::string& fallback = "") const {
    auto it = raw_computed.find(prop_name);
    return it != raw_computed.end() ? it->second : fallback;
  }

  // Наследование наследуемых CSS-свойств от родителя.
  static ComputedValues inherit_from(const ComputedValues& parent) {
    ComputedValues child;
    child.color = parent.color;
    child.visibility = parent.visibility;
    child.writing_mode = parent.writing_mode;
    child.font_size = parent.font_size;
    child.font_weight = parent.font_weight;
    child.font_style = parent.font_style;
    child.font_family = parent.font_family;
    child.line_height = parent.line_height;
    child.line_height_normal = parent.line_height_normal;
    child.text_align = parent.text_align;
    child.white_space = parent.white_space;
    child.letter_spacing = parent.letter_spacing;
    child.word_spacing = parent.word_spacing;
    child.text_indent = parent.text_indent;
    child.list_style_type = parent.list_style_type;
    child.custom_properties = parent.custom_properties;
    return child;
  }
};

}  // namespace style::values::computed

/* MPL 2.0 - style/logical_geometry
 *
 * Логическая геометрия и режимы письма CSS Writing Modes Level 4
 * (перевод servo/components/style/logical_geometry.rs).
 */
#pragma once

#include <cstdint>

namespace style {

enum class WritingMode : uint8_t {
  HorizontalTb = 0,
  VerticalRl,
  VerticalLr,
  SidewaysRl,
  SidewaysLr,
};

enum class TextDirection : uint8_t {
  Ltr = 0,
  Rtl,
};

enum class LogicalSide : uint8_t {
  BlockStart = 0,
  BlockEnd,
  InlineStart,
  InlineEnd,
};

enum class PhysicalSide : uint8_t {
  Top = 0,
  Right,
  Bottom,
  Left,
};

struct ComputedWritingMode {
  WritingMode writing_mode{WritingMode::HorizontalTb};
  TextDirection direction{TextDirection::Ltr};

  constexpr bool is_horizontal() const noexcept {
    return writing_mode == WritingMode::HorizontalTb;
  }
  constexpr bool is_vertical() const noexcept { return !is_horizontal(); }
  constexpr bool is_ltr() const noexcept {
    return direction == TextDirection::Ltr;
  }
  constexpr bool is_rtl() const noexcept {
    return direction == TextDirection::Rtl;
  }
  constexpr bool is_vertical_lr() const noexcept {
    return writing_mode == WritingMode::VerticalLr;
  }
  constexpr bool is_vertical_rl() const noexcept {
    return writing_mode == WritingMode::VerticalRl;
  }
};

constexpr PhysicalSide logical_to_physical(LogicalSide side,
                                           WritingMode wm,
                                           TextDirection dir) noexcept {
  const bool rtl = (dir == TextDirection::Rtl);
  switch (wm) {
    case WritingMode::HorizontalTb:
      switch (side) {
        case LogicalSide::BlockStart: return PhysicalSide::Top;
        case LogicalSide::BlockEnd: return PhysicalSide::Bottom;
        case LogicalSide::InlineStart: return rtl ? PhysicalSide::Right : PhysicalSide::Left;
        case LogicalSide::InlineEnd: return rtl ? PhysicalSide::Left : PhysicalSide::Right;
      }
      break;
    case WritingMode::VerticalRl:
    case WritingMode::SidewaysRl:
      switch (side) {
        case LogicalSide::BlockStart: return PhysicalSide::Right;
        case LogicalSide::BlockEnd: return PhysicalSide::Left;
        case LogicalSide::InlineStart: return rtl ? PhysicalSide::Bottom : PhysicalSide::Top;
        case LogicalSide::InlineEnd: return rtl ? PhysicalSide::Top : PhysicalSide::Bottom;
      }
      break;
    case WritingMode::VerticalLr:
      switch (side) {
        case LogicalSide::BlockStart: return PhysicalSide::Left;
        case LogicalSide::BlockEnd: return PhysicalSide::Right;
        case LogicalSide::InlineStart: return rtl ? PhysicalSide::Bottom : PhysicalSide::Top;
        case LogicalSide::InlineEnd: return rtl ? PhysicalSide::Top : PhysicalSide::Bottom;
      }
      break;
    case WritingMode::SidewaysLr:
      switch (side) {
        case LogicalSide::BlockStart: return PhysicalSide::Left;
        case LogicalSide::BlockEnd: return PhysicalSide::Right;
        case LogicalSide::InlineStart: return rtl ? PhysicalSide::Top : PhysicalSide::Bottom;
        case LogicalSide::InlineEnd: return rtl ? PhysicalSide::Bottom : PhysicalSide::Top;
      }
      break;
  }
  return PhysicalSide::Top;
}

struct LogicalMargin {
  float block_start{0.0f};
  float inline_end{0.0f};
  float block_end{0.0f};
  float inline_start{0.0f};

  constexpr LogicalMargin() = default;
  // Соответствует CSS-порядку top(block_start), right(inline_end),
  // bottom(block_end), left(inline_start).
  constexpr LogicalMargin(float bs, float ie, float be, float is) noexcept
      : block_start(bs), inline_end(ie), block_end(be), inline_start(is) {}

  constexpr float block_sum() const noexcept { return block_start + block_end; }
  constexpr float inline_sum() const noexcept { return inline_start + inline_end; }
};

struct LogicalSize {
  float inline_size{0.0f};
  float block_size{0.0f};
};

}  // namespace style

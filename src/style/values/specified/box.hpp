/* MPL 2.0 - style/values/specified/box
 *
 * Свойства блочной модели, Flexbox и Grid CSS
 * (перевод servo/components/style/values/specified/box.rs).
 */
#pragma once

#include <cstdint>

namespace style::values::specified {

enum class Display : uint8_t {
  Inline = 0,
  Block,
  InlineBlock,
  Flex,
  InlineFlex,
  Grid,
  InlineGrid,
  Table,
  TableRowGroup,
  TableHeaderGroup,
  TableFooterGroup,
  TableRow,
  TableCell,
  ListItem,
  Contents,
  None,
};

enum class Position : uint8_t {
  Static = 0,
  Relative,
  Absolute,
  Fixed,
  Sticky,
};

enum class Float : uint8_t {
  None = 0,
  Left,
  Right,
};

enum class Clear : uint8_t {
  None = 0,
  Left,
  Right,
  Both,
};

enum class Overflow : uint8_t {
  Visible = 0,
  Hidden,
  Scroll,
  Auto,
  Clip,
};

enum class BoxSizing : uint8_t {
  ContentBox = 0,
  BorderBox,
};

enum class Visibility : uint8_t {
  Visible = 0,
  Hidden,
  Collapse,
};

enum class BorderStyle : uint8_t {
  None = 0,
  Hidden,
  Dotted,
  Dashed,
  Solid,
  Double,
  Groove,
  Ridge,
  Inset,
  Outset,
};

enum class FlexDirection : uint8_t {
  Row = 0,
  RowReverse,
  Column,
  ColumnReverse,
};

enum class FlexWrap : uint8_t {
  NoWrap = 0,
  Wrap,
  WrapReverse,
};

enum class JustifyContent : uint8_t {
  FlexStart = 0,
  FlexEnd,
  Center,
  SpaceBetween,
  SpaceAround,
  SpaceEvenly,
};

enum class AlignItems : uint8_t {
  Stretch = 0,
  FlexStart,
  FlexEnd,
  Center,
  Baseline,
};

enum class AlignContent : uint8_t {
  Stretch = 0,
  FlexStart,
  FlexEnd,
  Center,
  SpaceBetween,
  SpaceAround,
  SpaceEvenly,
};

enum class TextAlign : uint8_t {
  Start = 0,
  End,
  Left,
  Right,
  Center,
  Justify,
};

enum class WhiteSpace : uint8_t {
  Normal = 0,
  NoWrap,
  Pre,
  PreWrap,
  PreLine,
};

}  // namespace style::values::specified

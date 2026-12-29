/* MPL 2.0 - layout/layout_engine
 *
 * Движок раскладки Gecko (архитектурный перевод layout/base/PresShell,
 * layout/generic/nsBlockFrame, nsInlineFrame, nsFlexContainerFrame,
 * nsGridContainerFrame, layout/tables/, layout/painting/nsDisplayList):
 *   - построение дерева фреймов (Frame Tree) по вычисленным стилям Stylo
 *   - Block Formatting Context (блочная модель, box-sizing, margin: auto,
 *     схлопывание вертикальных отступов margin collapsing)
 *   - Inline Formatting Context (перенос слов по ширине контейнера, text-align)
 *   - Flexbox (row/column, wrap, flex-grow/shrink/basis, justify-content, align-items, gap, order)
 *   - CSS Grid (px, %, fr, auto, minmax треки, grid-column/grid-row, gap)
 *   - Таблицы (table / table-row / table-cell) и позиционирование (relative/absolute/fixed)
 *   - Построение дисплей-листа WebRender с z-index, клипами, тенями, градиентами и <canvas>
 */
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "dom/dom.hpp"
#include "style/values/computed/types.hpp"
#include "webrender/renderer.hpp"
#include "webrender/webrender_api.hpp"

namespace layout {

struct Rect {
  float x{0.0f};
  float y{0.0f};
  float width{0.0f};
  float height{0.0f};

  float right() const noexcept { return x + width; }
  float bottom() const noexcept { return y + height; }
  webrender::LayoutRect toWr() const noexcept { return {x, y, width, height}; }
};

struct EdgeSizes {
  float top{0.0f};
  float right{0.0f};
  float bottom{0.0f};
  float left{0.0f};
};

enum class BoxKind : uint8_t {
  Block = 0,
  Inline,
  InlineBlock,
  Flex,
  Grid,
  Table,
  TableRow,
  TableCell,
  Text,
  Canvas,
  Image,
  Svg,
  FormControl,
  HorizontalRule,
  AnonymousBlock,
};

struct TextLine {
  std::string text;
  float x{0.0f};
  float y{0.0f};
  float width{0.0f};
  float height{0.0f};
};

struct LayoutBox {
  BoxKind kind{BoxKind::Block};
  dom::Node* node{nullptr};
  style::values::computed::ComputedValues style{};

  Rect contentBox{};
  EdgeSizes padding{};
  EdgeSizes border{};
  EdgeSizes margin{};

  std::string rawText;
  std::string listMarker;
  Rect containingBlock{};
  std::vector<TextLine> lines;
  uint64_t hitTag{0};

  std::vector<std::unique_ptr<LayoutBox>> children;

  Rect paddingBox() const noexcept {
    return {contentBox.x - padding.left, contentBox.y - padding.top,
            contentBox.width + padding.left + padding.right,
            contentBox.height + padding.top + padding.bottom};
  }

  Rect borderBox() const noexcept {
    Rect p = paddingBox();
    return {p.x - border.left, p.y - border.top,
            p.width + border.left + border.right,
            p.height + border.top + border.bottom};
  }

  Rect marginBox() const noexcept {
    Rect b = borderBox();
    return {b.x - margin.left, b.y - margin.top,
            b.width + margin.left + margin.right,
            b.height + margin.top + margin.bottom};
  }

  bool isOutOfFlow() const noexcept {
    // Текстовый фрейм наследует стиль родителя, но всегда участвует в инлайновом
    // потоке своего родительского контейнера (даже внутри position: absolute/fixed).
    return kind != BoxKind::Text &&
           (style.position == style::values::specified::Position::Absolute ||
            style.position == style::values::specified::Position::Fixed);
  }
};

// Главный контроллер раскладки и отрисовки документа (аналог mozilla::PresShell).
class PresShell {
 public:
  PresShell() = default;

  // Построение Frame Tree и полный reflow для вьюпорта.
  void reflow(dom::Document& doc, float viewportWidth, float viewportHeight);

  // Построение дисплей-листа WebRender из рассчитанного Frame Tree.
  webrender::BuiltDisplayList buildDisplayList(
      webrender::ResourceStore& resources,
      webrender::LayoutPoint scrollOffset = {0.0f, 0.0f},
      uint64_t epoch = 1) const;

  // Поиск LayoutBox для элемента DOM (для тестов и DevTools Box Model).
  const LayoutBox* findBoxForElement(const dom::Element* el) const noexcept;
  dom::Element* elementForHitTag(uint64_t tag) const noexcept;

  // Прямой хит-тест по координатам вьюпорта.
  dom::Element* hitTest(float x, float y,
                        webrender::LayoutPoint scrollOffset = {0.0f, 0.0f}) const;

  const LayoutBox* rootBox() const noexcept { return mRoot.get(); }
  float viewportWidth() const noexcept { return mViewportW; }
  float viewportHeight() const noexcept { return mViewportH; }
  float contentHeight() const noexcept {
    return mRoot ? mRoot->marginBox().bottom() : 0.0f;
  }

 private:
  std::unique_ptr<LayoutBox> BuildFrameTree(
      dom::Node& node,
      const style::values::computed::ComputedValues& parentStyle,
      std::unordered_map<std::string, int32_t>& counters);
  void LayoutBlock(LayoutBox& box, float containingW, float containingH,
                   float originX, float originY);
  void LayoutFlex(LayoutBox& box, float containingW, float containingH,
                  float originX, float originY);
  void LayoutGrid(LayoutBox& box, float containingW, float containingH,
                  float originX, float originY);
  void LayoutTable(LayoutBox& box, float containingW, float containingH,
                   float originX, float originY);
  void LayoutText(LayoutBox& box, float maxWidth, float originX, float originY);
  void LayoutPositionedChildren(LayoutBox& box, float viewportW, float viewportH);
  void ShiftSubtree(LayoutBox& box, float dx, float dy);

  void PaintBox(const LayoutBox& box, webrender::DisplayListBuilder& dl,
                webrender::ResourceStore& resources,
                webrender::LayoutPoint scrollOffset) const;

  std::unique_ptr<LayoutBox> mRoot;
  float mViewportW{1280.0f};
  float mViewportH{720.0f};
  uint64_t mNextHitTag{1};
  std::unordered_map<const dom::Element*, const LayoutBox*> mElementToBox;
  std::unordered_map<uint64_t, dom::Element*> mTagToElement;
};

}  // namespace layout

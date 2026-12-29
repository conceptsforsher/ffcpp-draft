/* MPL 2.0 - webrender/webrender_api
 *
 * Типы API, примитивы дисплей-листов, пространственные узлы, клипы,
 * градиенты, тени, фильтры и строитель DisplayListBuilder
 * (архитектурный перевод gfx/wr/webrender_api/src/).
 */
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace webrender {

//-----------------------------------------------------------------------------
// Базовая геометрия и цвета (webrender_api/src/units.rs, color.rs)
//-----------------------------------------------------------------------------

struct LayoutPoint {
  float x{0.0f};
  float y{0.0f};
};

struct LayoutSize {
  float width{0.0f};
  float height{0.0f};
};

struct LayoutRect {
  float x{0.0f};
  float y{0.0f};
  float width{0.0f};
  float height{0.0f};

  float right() const noexcept { return x + width; }
  float bottom() const noexcept { return y + height; }
  bool isEmpty() const noexcept { return width <= 0.0f || height <= 0.0f; }

  bool contains(float px, float py) const noexcept {
    return px >= x && px < right() && py >= y && py < bottom();
  }

  LayoutRect intersect(const LayoutRect& o) const noexcept {
    float nx = x > o.x ? x : o.x;
    float ny = y > o.y ? y : o.y;
    float nr = right() < o.right() ? right() : o.right();
    float nb = bottom() < o.bottom() ? bottom() : o.bottom();
    if (nr <= nx || nb <= ny) return {nx, ny, 0.0f, 0.0f};
    return {nx, ny, nr - nx, nb - ny};
  }
};

struct LayoutSideOffsets {
  float top{0.0f};
  float right{0.0f};
  float bottom{0.0f};
  float left{0.0f};
};

struct BorderRadius {
  float topLeft{0.0f};
  float topRight{0.0f};
  float bottomRight{0.0f};
  float bottomLeft{0.0f};

  static constexpr BorderRadius uniform(float r) noexcept {
    return {r, r, r, r};
  }
  bool isZero() const noexcept {
    return topLeft <= 0.0f && topRight <= 0.0f && bottomRight <= 0.0f &&
           bottomLeft <= 0.0f;
  }
};

struct ColorF {
  float r{0.0f};
  float g{0.0f};
  float b{0.0f};
  float a{1.0f};

  static constexpr ColorF fromU8(uint8_t r, uint8_t g, uint8_t b,
                                 uint8_t a = 255) noexcept {
    return {r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
  }
  static constexpr ColorF transparent() noexcept { return {0, 0, 0, 0}; }
  static constexpr ColorF white() noexcept { return {1, 1, 1, 1}; }
  static constexpr ColorF black() noexcept { return {0, 0, 0, 1}; }
};

struct ColorU {
  uint8_t r{0};
  uint8_t g{0};
  uint8_t b{0};
  uint8_t a{255};
};

struct Transform4F {
  std::array<float, 16> m{
      1, 0, 0, 0,
      0, 1, 0, 0,
      0, 0, 1, 0,
      0, 0, 0, 1,
  };

  static Transform4F identity() noexcept { return {}; }
  static Transform4F translation(float tx, float ty, float tz = 0.0f) noexcept {
    Transform4F t;
    t.m[3] = tx;
    t.m[7] = ty;
    t.m[11] = tz;
    return t;
  }
  static Transform4F scale(float sx, float sy) noexcept {
    Transform4F t;
    t.m[0] = sx;
    t.m[5] = sy;
    return t;
  }

  LayoutPoint transformPoint(LayoutPoint p) const noexcept {
    float x = m[0] * p.x + m[1] * p.y + m[3];
    float y = m[4] * p.x + m[5] * p.y + m[7];
    float w = m[12] * p.x + m[13] * p.y + m[15];
    if (w != 0.0f && w != 1.0f) {
      x /= w;
      y /= w;
    }
    return {x, y};
  }

  bool isIdentity() const noexcept {
    return m[0] == 1 && m[1] == 0 && m[2] == 0 && m[3] == 0 &&
           m[4] == 0 && m[5] == 1 && m[6] == 0 && m[7] == 0 &&
           m[8] == 0 && m[9] == 0 && m[10] == 1 && m[11] == 0 &&
           m[12] == 0 && m[13] == 0 && m[14] == 0 && m[15] == 1;
  }
};

//-----------------------------------------------------------------------------
// Идентификаторы ресурсов, клипов, градиентов, режимов наложения и фильтров
//-----------------------------------------------------------------------------

struct PipelineId {
  uint32_t namespaceId{0};
  uint32_t id{0};
  bool operator==(const PipelineId& o) const noexcept {
    return namespaceId == o.namespaceId && id == o.id;
  }
};

struct ImageKey {
  uint64_t id{0};
  bool valid() const noexcept { return id != 0; }
};

enum class BorderStyle : uint8_t {
  None = 0,
  Solid,
  Dashed,
  Dotted,
  Double,
};

struct BorderSideSpec {
  float width{0.0f};
  BorderStyle style{BorderStyle::None};
  ColorF color{ColorF::black()};
};

enum class MixBlendMode : uint8_t {
  Normal = 0,
  Multiply,
  Screen,
  Overlay,
  Darken,
  Lighten,
  Difference,
};

enum class FilterKind : uint8_t {
  Blur = 0,
  Brightness,
  Contrast,
  Grayscale,
  Invert,
  Sepia,
  Opacity,
};

struct FilterOp {
  FilterKind kind{FilterKind::Blur};
  float amount{0.0f};
};

struct GradientStop {
  float offset{0.0f};  // 0.0 .. 1.0
  ColorF color;
};

//-----------------------------------------------------------------------------
// Элементы дисплей-листа (webrender_api/src/display_item.rs)
//-----------------------------------------------------------------------------

struct RectItem {
  LayoutRect bounds;
  ColorF color;
  BorderRadius radius{};
  uint64_t hitTag{0};
};

struct BorderItem {
  LayoutRect bounds;
  BorderSideSpec top;
  BorderSideSpec right;
  BorderSideSpec bottom;
  BorderSideSpec left;
  BorderRadius radius{};
};

struct BoxShadowItem {
  LayoutRect boxBounds;
  LayoutPoint offset;
  ColorF color;
  float blurRadius{0.0f};
  float spreadRadius{0.0f};
  BorderRadius borderRadius{};
  bool inset{false};
};

struct LinearGradientItem {
  LayoutRect bounds;
  LayoutPoint startPoint;  // В локальных координатах bounds
  LayoutPoint endPoint;
  std::vector<GradientStop> stops;
  BorderRadius radius{};
  bool repeat{false};
};

struct RadialGradientItem {
  LayoutRect bounds;
  LayoutPoint center;
  LayoutSize radiusXY;
  std::vector<GradientStop> stops;
  BorderRadius borderRadius{};
};

struct TextItem {
  LayoutRect bounds;
  LayoutPoint origin;  // Базовая верхняя левая точка строки
  std::string text;
  float fontSize{16.0f};
  float fontWeight{400.0f};
  ColorF color{ColorF::black()};
  bool underline{false};
  bool lineThrough{false};
  uint64_t hitTag{0};
};

struct ImageItem {
  LayoutRect bounds;
  ImageKey imageKey;
  BorderRadius radius{};
  float opacity{1.0f};
  uint64_t hitTag{0};
};

struct PushClipItem {
  LayoutRect clipRect;
  BorderRadius radius{};
};

struct PopClipItem {};

struct PushStackingContextItem {
  LayoutRect bounds;
  Transform4F transform{Transform4F::identity()};
  float opacity{1.0f};
  MixBlendMode blendMode{MixBlendMode::Normal};
  std::vector<FilterOp> filters;
  LayoutPoint scrollOffset{0.0f, 0.0f};
  uint64_t hitTag{0};
};

struct PopStackingContextItem {};

using DisplayItem = std::variant<
    RectItem,
    BorderItem,
    BoxShadowItem,
    LinearGradientItem,
    RadialGradientItem,
    TextItem,
    ImageItem,
    PushClipItem,
    PopClipItem,
    PushStackingContextItem,
    PopStackingContextItem>;

struct BuiltDisplayList {
  PipelineId pipelineId{0, 1};
  LayoutSize contentSize{0.0f, 0.0f};
  std::vector<DisplayItem> items;
  uint64_t epoch{1};
};

// Построитель дисплей-листа (webrender_api/src/display_list.rs).
class DisplayListBuilder {
 public:
  explicit DisplayListBuilder(PipelineId pipeline = {0, 1},
                              LayoutSize contentSize = {1280.0f, 720.0f})
      : mPipeline(pipeline), mContentSize(contentSize) {}

  void pushRect(LayoutRect bounds, ColorF color,
                BorderRadius radius = {}, uint64_t hitTag = 0) {
    mItems.emplace_back(RectItem{bounds, color, radius, hitTag});
  }

  void pushBorder(const BorderItem& item) {
    mItems.emplace_back(item);
  }

  void pushBoxShadow(const BoxShadowItem& item) {
    mItems.emplace_back(item);
  }

  void pushLinearGradient(const LinearGradientItem& item) {
    mItems.emplace_back(item);
  }

  void pushRadialGradient(const RadialGradientItem& item) {
    mItems.emplace_back(item);
  }

  void pushText(LayoutPoint origin, std::string text, float fontSize,
                ColorF color, float fontWeight = 400.0f,
                bool underline = false, bool lineThrough = false,
                uint64_t hitTag = 0) {
    LayoutRect b{origin.x, origin.y,
                 static_cast<float>(text.size()) * fontSize * 0.6f,
                 fontSize * 1.25f};
    mItems.emplace_back(TextItem{b, origin, std::move(text), fontSize,
                                 fontWeight, color, underline, lineThrough,
                                 hitTag});
  }

  void pushImage(LayoutRect bounds, ImageKey key, BorderRadius radius = {},
                 float opacity = 1.0f, uint64_t hitTag = 0) {
    mItems.emplace_back(ImageItem{bounds, key, radius, opacity, hitTag});
  }

  void pushClip(LayoutRect rect, BorderRadius radius = {}) {
    mItems.emplace_back(PushClipItem{rect, radius});
  }

  void popClip() {
    mItems.emplace_back(PopClipItem{});
  }

  void pushStackingContext(const PushStackingContextItem& ctx) {
    mItems.emplace_back(ctx);
  }

  void popStackingContext() {
    mItems.emplace_back(PopStackingContextItem{});
  }

  size_t itemCount() const noexcept { return mItems.size(); }

  BuiltDisplayList finalize(uint64_t epoch = 1) {
    BuiltDisplayList list;
    list.pipelineId = mPipeline;
    list.contentSize = mContentSize;
    list.items = std::move(mItems);
    list.epoch = epoch;
    return list;
  }

 private:
  PipelineId mPipeline;
  LayoutSize mContentSize;
  std::vector<DisplayItem> mItems;
};

}  // namespace webrender

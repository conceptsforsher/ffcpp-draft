/* MPL 2.0 - layout/layout_engine
 *
 * Реализация алгоритмов раскладки Gecko (Block, Inline/Text wrapping,
 * Flexbox, CSS Grid, Table, Positioned/z-index) и генерации DisplayList
 * для WebRender.
 */
#include "layout/layout_engine.hpp"
#include "layout/svg_renderer.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <sstream>

#include "style/color/convert.hpp"
#include "webrender/swgl.hpp"

namespace layout {

namespace {

using style::values::specified::AlignContent;
using style::values::specified::AlignItems;
using style::values::specified::BoxSizing;
using style::values::specified::Display;
using style::values::specified::FlexDirection;
using style::values::specified::FlexWrap;
using style::values::specified::JustifyContent;
using style::values::specified::Position;
using style::values::specified::TextAlign;
using style::values::specified::WhiteSpace;

webrender::ColorF ToWrColor(const style::color::RGBAColor& c) noexcept {
  return {c.red, c.green, c.blue, c.alpha};
}

webrender::BorderStyle ToWrBorderStyle(
    style::values::specified::BorderStyle s) noexcept {
  switch (s) {
    case style::values::specified::BorderStyle::Solid:
      return webrender::BorderStyle::Solid;
    case style::values::specified::BorderStyle::Dashed:
      return webrender::BorderStyle::Dashed;
    case style::values::specified::BorderStyle::Dotted:
      return webrender::BorderStyle::Dotted;
    case style::values::specified::BorderStyle::Double:
      return webrender::BorderStyle::Double;
    default:
      return webrender::BorderStyle::None;
  }
}

std::string CollapseWhitespace(std::string_view in, WhiteSpace ws) {
  if (ws == WhiteSpace::Pre || ws == WhiteSpace::PreWrap) {
    return std::string(in);
  }
  std::string out;
  out.reserve(in.size());
  bool prevSpace = false;
  for (unsigned char c : in) {
    if (std::isspace(c)) {
      if (!prevSpace) {
        out.push_back(' ');
        prevSpace = true;
      }
    } else {
      out.push_back(static_cast<char>(c));
      prevSpace = false;
    }
  }
  return out;
}

bool IsAllWhitespace(std::string_view s) {
  return std::all_of(s.begin(), s.end(),
                     [](unsigned char c) { return std::isspace(c) != 0; });
}

void FillBoxEdges(LayoutBox& box) {
  const auto& s = box.style;
  box.margin = {s.margin.top, s.margin.right, s.margin.bottom, s.margin.left};
  box.padding = {s.padding.top, s.padding.right, s.padding.bottom, s.padding.left};
  box.border = {
      s.border_top.style == style::values::specified::BorderStyle::None ? 0.0f : s.border_top.width,
      s.border_right.style == style::values::specified::BorderStyle::None ? 0.0f : s.border_right.width,
      s.border_bottom.style == style::values::specified::BorderStyle::None ? 0.0f : s.border_bottom.width,
      s.border_left.style == style::values::specified::BorderStyle::None ? 0.0f : s.border_left.width,
  };
}

float ResolveSpecifiedWidth(const LayoutBox& box, float containingW,
                            float vw, float vh) {
  const auto& s = box.style;
  float w = s.width.resolve(containingW, s.font_size, 16.0f, vw, vh);
  if (s.box_sizing == BoxSizing::BorderBox) {
    w = std::max(0.0f, w - box.padding.left - box.padding.right -
                           box.border.left - box.border.right);
  }
  float minW = s.min_width.resolve(containingW, s.font_size, 16.0f, vw, vh);
  if (w < minW) w = minW;
  if (s.max_width.has_value() && !s.max_width->is_auto) {
    float maxW = s.max_width->resolve(containingW, s.font_size, 16.0f, vw, vh);
    if (w > maxW) w = maxW;
  }
  return w;
}

float ResolveSpecifiedHeight(const LayoutBox& box, float containingH,
                             float vw, float vh) {
  const auto& s = box.style;
  float h = s.height.resolve(containingH, s.font_size, 16.0f, vw, vh);
  if (s.box_sizing == BoxSizing::BorderBox) {
    h = std::max(0.0f, h - box.padding.top - box.padding.bottom -
                           box.border.top - box.border.bottom);
  }
  float minH = s.min_height.resolve(containingH, s.font_size, 16.0f, vw, vh);
  if (h < minH) h = minH;
  if (s.max_height.has_value() && !s.max_height->is_auto) {
    float maxH = s.max_height->resolve(containingH, s.font_size, 16.0f, vw, vh);
    if (h > maxH) h = maxH;
  }
  return h;
}

// Парсинг linear-gradient(...) из background-image для WebRender.
bool TryParseLinearGradient(std::string_view bgImage, const Rect& bounds,
                            webrender::LinearGradientItem& out) {
  auto pos = bgImage.find("linear-gradient(");
  if (pos == std::string_view::npos) return false;
  auto end = bgImage.rfind(')');
  if (end == std::string_view::npos || end <= pos + 16) return false;
  std::string_view inner = bgImage.substr(pos + 16, end - (pos + 16));

  // Разделяем аргументы верхнего уровня (не режем внутри rgb(...))
  std::vector<std::string> parts;
  int paren = 0;
  size_t start = 0;
  for (size_t i = 0; i <= inner.size(); ++i) {
    if (i < inner.size()) {
      if (inner[i] == '(') ++paren;
      else if (inner[i] == ')') --paren;
    }
    if (i == inner.size() || (inner[i] == ',' && paren == 0)) {
      std::string p(inner.substr(start, i - start));
      size_t l = 0;
      while (l < p.size() && std::isspace(static_cast<unsigned char>(p[l]))) ++l;
      size_t r = p.size();
      while (r > l && std::isspace(static_cast<unsigned char>(p[r - 1]))) --r;
      if (r > l) parts.push_back(p.substr(l, r - l));
      start = i + 1;
    }
  }
  if (parts.size() < 2) return false;

  out.bounds = bounds.toWr();
  out.startPoint = {0.0f, 0.0f};
  out.endPoint = {0.0f, bounds.height};

  size_t colorStart = 0;
  std::string first = parts[0];
  if (first.find("to right") != std::string::npos || first == "90deg") {
    out.startPoint = {0.0f, 0.0f};
    out.endPoint = {bounds.width, 0.0f};
    colorStart = 1;
  } else if (first.find("to left") != std::string::npos || first == "270deg") {
    out.startPoint = {bounds.width, 0.0f};
    out.endPoint = {0.0f, 0.0f};
    colorStart = 1;
  } else if (first.find("to top") != std::string::npos || first == "0deg") {
    out.startPoint = {0.0f, bounds.height};
    out.endPoint = {0.0f, 0.0f};
    colorStart = 1;
  } else if (first.find("to bottom") != std::string::npos || first == "180deg") {
    colorStart = 1;
  } else if (first.find("deg") != std::string::npos) {
    float deg = std::strtof(first.c_str(), nullptr);
    float rad = (deg - 90.0f) * 3.14159265f / 180.0f;
    float cx = bounds.width * 0.5f;
    float cy = bounds.height * 0.5f;
    float dx = std::cos(rad) * cx;
    float dy = std::sin(rad) * cy;
    out.startPoint = {cx - dx, cy - dy};
    out.endPoint = {cx + dx, cy + dy};
    colorStart = 1;
  }

  size_t count = parts.size() - colorStart;
  if (count < 2) return false;
  out.stops.clear();
  for (size_t i = 0; i < count; ++i) {
    auto col = style::color::parse_css_color(parts[colorStart + i]);
    if (!col) continue;
    float offset = static_cast<float>(i) / static_cast<float>(count - 1);
    out.stops.push_back({offset, ToWrColor(*col)});
  }
  return out.stops.size() >= 2;
}

// Парсинг radial-gradient(...) из background-image для WebRender.
bool TryParseRadialGradient(std::string_view bgImage, const Rect& bounds,
                            webrender::RadialGradientItem& out) {
  auto pos = bgImage.find("radial-gradient(");
  if (pos == std::string_view::npos) return false;
  auto end = bgImage.rfind(')');
  if (end == std::string_view::npos || end <= pos + 16) return false;
  std::string_view inner = bgImage.substr(pos + 16, end - (pos + 16));

  std::vector<std::string> parts;
  int paren = 0;
  size_t start = 0;
  for (size_t i = 0; i <= inner.size(); ++i) {
    if (i < inner.size()) {
      if (inner[i] == '(') ++paren;
      else if (inner[i] == ')') --paren;
    }
    if (i == inner.size() || (inner[i] == ',' && paren == 0)) {
      std::string p(inner.substr(start, i - start));
      size_t l = 0;
      while (l < p.size() && std::isspace(static_cast<unsigned char>(p[l]))) ++l;
      size_t r = p.size();
      while (r > l && std::isspace(static_cast<unsigned char>(p[r - 1]))) --r;
      if (r > l) parts.push_back(p.substr(l, r - l));
      start = i + 1;
    }
  }
  if (parts.size() < 2) return false;

  out.bounds = bounds.toWr();
  out.center = {bounds.width * 0.5f, bounds.height * 0.5f};
  out.radiusXY = {bounds.width * 0.5f, bounds.height * 0.5f};

  size_t colorStart = 0;
  std::string first = parts[0];
  if (first.find("circle") != std::string::npos ||
      first.find("ellipse") != std::string::npos ||
      first.find("at ") != std::string::npos) {
    if (first.find("circle") != std::string::npos) {
      float r = std::max(bounds.width, bounds.height) * 0.5f;
      out.radiusXY = {r, r};
    }
    colorStart = 1;
  }

  size_t count = parts.size() - colorStart;
  if (count < 2) return false;
  out.stops.clear();
  for (size_t i = 0; i < count; ++i) {
    auto col = style::color::parse_css_color(parts[colorStart + i]);
    if (!col) continue;
    float offset = static_cast<float>(i) / static_cast<float>(count - 1);
    out.stops.push_back({offset, ToWrColor(*col)});
  }
  return out.stops.size() >= 2;
}

// Парсинг CSS clip-path: inset(t [r [b [l]]] [round rad]) | circle(r [at cx cy]).
bool TryParseClipPath(std::string_view clipStr, const Rect& bb,
                      webrender::LayoutRect& outRect,
                      webrender::BorderRadius& outRad) {
  if (clipStr.empty() || clipStr == "none") return false;
  auto lp = clipStr.find('(');
  auto rp = clipStr.rfind(')');
  if (lp == std::string_view::npos || rp == std::string_view::npos || rp <= lp) {
    return false;
  }
  std::string fn(clipStr.substr(0, lp));
  std::string inner(clipStr.substr(lp + 1, rp - lp - 1));
  auto resolveLen = [](const std::string& tok, float basis) -> float {
    float v = std::strtof(tok.c_str(), nullptr);
    if (tok.find('%') != std::string::npos) return basis * (v * 0.01f);
    return v;
  };
  auto splitWs = [](std::string_view s) {
    std::vector<std::string> res;
    size_t i = 0;
    while (i < s.size()) {
      while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
      size_t st = i;
      while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
      if (i > st) res.emplace_back(s.substr(st, i - st));
    }
    return res;
  };

  if (fn == "inset") {
    auto toks = splitWs(inner);
    if (toks.empty()) return false;
    std::vector<std::string> sides;
    float roundPx = 0.0f;
    for (size_t i = 0; i < toks.size(); ++i) {
      if (toks[i] == "round" && i + 1 < toks.size()) {
        roundPx = resolveLen(toks[i + 1], std::min(bb.width, bb.height));
        break;
      }
      sides.push_back(toks[i]);
    }
    if (sides.empty()) return false;
    float t = resolveLen(sides[0], bb.height);
    float r = (sides.size() >= 2) ? resolveLen(sides[1], bb.width) : t;
    float b = (sides.size() >= 3) ? resolveLen(sides[2], bb.height) : t;
    float l = (sides.size() >= 4) ? resolveLen(sides[3], bb.width) : r;
    outRect = {bb.x + l, bb.y + t, std::max(0.0f, bb.width - l - r),
               std::max(0.0f, bb.height - t - b)};
    outRad = webrender::BorderRadius::uniform(roundPx);
    return true;
  }

  if (fn == "circle") {
    auto toks = splitWs(inner);
    float radius = std::min(bb.width, bb.height) * 0.5f;
    float cx = bb.width * 0.5f;
    float cy = bb.height * 0.5f;
    if (!toks.empty() && toks[0] != "at") {
      radius = resolveLen(toks[0], std::min(bb.width, bb.height));
    }
    for (size_t i = 0; i < toks.size(); ++i) {
      if (toks[i] == "at") {
        if (i + 1 < toks.size()) cx = resolveLen(toks[i + 1], bb.width);
        if (i + 2 < toks.size()) cy = resolveLen(toks[i + 2], bb.height);
        break;
      }
    }
    radius = std::max(0.0f, radius);
    outRect = {bb.x + cx - radius, bb.y + cy - radius, radius * 2.0f, radius * 2.0f};
    outRad = webrender::BorderRadius::uniform(radius);
    return true;
  }
  return false;
}

webrender::MixBlendMode ParseCssBlendMode(std::string_view bm) noexcept {
  if (bm == "multiply") return webrender::MixBlendMode::Multiply;
  if (bm == "screen") return webrender::MixBlendMode::Screen;
  if (bm == "overlay") return webrender::MixBlendMode::Overlay;
  if (bm == "darken") return webrender::MixBlendMode::Darken;
  if (bm == "lighten") return webrender::MixBlendMode::Lighten;
  if (bm == "difference") return webrender::MixBlendMode::Difference;
  return webrender::MixBlendMode::Normal;
}

std::vector<webrender::FilterOp> ParseCssFilterList(std::string_view filterStr) {
  std::vector<webrender::FilterOp> ops;
  if (filterStr.empty() || filterStr == "none") return ops;
  size_t pos = 0;
  while (pos < filterStr.size()) {
    while (pos < filterStr.size() && std::isspace(static_cast<unsigned char>(filterStr[pos]))) {
      ++pos;
    }
    size_t lp = filterStr.find('(', pos);
    if (lp == std::string_view::npos) break;
    size_t rp = filterStr.find(')', lp + 1);
    if (rp == std::string_view::npos) break;
    std::string fn(filterStr.substr(pos, lp - pos));
    for (char& c : fn) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    std::string arg(filterStr.substr(lp + 1, rp - lp - 1));
    pos = rp + 1;

    float v = std::strtof(arg.c_str(), nullptr);
    bool isPct = (arg.find('%') != std::string::npos);
    if (isPct && fn != "blur") v /= 100.0f;

    if (fn == "blur") ops.push_back({webrender::FilterKind::Blur, std::max(0.0f, v)});
    else if (fn == "brightness") ops.push_back({webrender::FilterKind::Brightness, std::max(0.0f, v)});
    else if (fn == "contrast") ops.push_back({webrender::FilterKind::Contrast, std::max(0.0f, v)});
    else if (fn == "grayscale") ops.push_back({webrender::FilterKind::Grayscale, std::clamp(v, 0.0f, 1.0f)});
    else if (fn == "invert") ops.push_back({webrender::FilterKind::Invert, std::clamp(v, 0.0f, 1.0f)});
    else if (fn == "sepia") ops.push_back({webrender::FilterKind::Sepia, std::clamp(v, 0.0f, 1.0f)});
    else if (fn == "opacity") ops.push_back({webrender::FilterKind::Opacity, std::clamp(v, 0.0f, 1.0f)});
  }
  return ops;
}

std::string FormatCounterValue(int32_t value, std::string_view styleName) {
  std::string low(styleName);
  for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if ((low == "upper-roman" || low == "lower-roman") && value > 0 && value < 4000) {
    static const std::pair<int32_t, const char*> kRoman[] = {
        {1000, "M"}, {900, "CM"}, {500, "D"}, {400, "CD"}, {100, "C"},
        {90, "XC"},  {50, "L"},   {40, "XL"}, {10, "X"},   {9, "IX"},
        {5, "V"},    {4, "IV"},   {1, "I"}};
    std::string out;
    int32_t rem = value;
    for (const auto& [num, sym] : kRoman) {
      while (rem >= num) {
        out += sym;
        rem -= num;
      }
    }
    if (low == "lower-roman") {
      for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
  }
  if ((low == "upper-alpha" || low == "lower-alpha") && value > 0 && value <= 26) {
    char base = (low == "upper-alpha") ? 'A' : 'a';
    return std::string(1, static_cast<char>(base + (value - 1)));
  }
  return std::to_string(value);
}

void ApplyCounterDirectives(std::string_view expr, bool isReset,
                            std::unordered_map<std::string, int32_t>& counters) {
  if (expr.empty()) return;
  std::vector<std::string> tokens;
  size_t i = 0;
  while (i < expr.size()) {
    while (i < expr.size() && std::isspace(static_cast<unsigned char>(expr[i]))) ++i;
    size_t start = i;
    while (i < expr.size() && !std::isspace(static_cast<unsigned char>(expr[i]))) ++i;
    if (i > start) tokens.emplace_back(expr.substr(start, i - start));
  }
  for (size_t idx = 0; idx < tokens.size(); ++idx) {
    const std::string& name = tokens[idx];
    if (name == "none") continue;
    int32_t amount = isReset ? 0 : 1;
    if (idx + 1 < tokens.size()) {
      char* endp = nullptr;
      long parsed = std::strtol(tokens[idx + 1].c_str(), &endp, 10);
      if (endp && *endp == '\0') {
        amount = static_cast<int32_t>(parsed);
        ++idx;
      }
    }
    if (isReset) {
      counters[name] = amount;
    } else {
      int64_t sum = static_cast<int64_t>(counters[name]) + static_cast<int64_t>(amount);
      counters[name] = static_cast<int32_t>(std::clamp<int64_t>(
          sum, std::numeric_limits<int32_t>::min(),
          std::numeric_limits<int32_t>::max()));
    }
  }
}

// Вычисление CSS-свойства content для ::before / ::after (строки, attr(), counter()).
std::string ResolveCssContent(
    std::string_view expr, const dom::Element& el,
    const std::unordered_map<std::string, int32_t>& counters) {
  std::string out;
  size_t i = 0;
  while (i < expr.size()) {
    while (i < expr.size() && std::isspace(static_cast<unsigned char>(expr[i]))) ++i;
    if (i >= expr.size()) break;

    if (expr[i] == '"' || expr[i] == '\'') {
      char quote = expr[i++];
      while (i < expr.size() && expr[i] != quote) {
        if (expr[i] == '\\' && i + 1 < expr.size()) {
          ++i;
          char esc = expr[i++];
          if (esc == 'n' || esc == 'a' || esc == 'A') out.push_back('\n');
          else out.push_back(esc);
        } else {
          out.push_back(expr[i++]);
        }
      }
      if (i < expr.size() && expr[i] == quote) ++i;
      continue;
    }

    size_t start = i;
    while (i < expr.size() && !std::isspace(static_cast<unsigned char>(expr[i])) &&
           expr[i] != '(' && expr[i] != '"' && expr[i] != '\'') {
      ++i;
    }
    std::string ident(expr.substr(start, i - start));
    for (char& c : ident) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    if (i < expr.size() && expr[i] == '(') {
      ++i;
      size_t argStart = i;
      int depth = 1;
      while (i < expr.size() && depth > 0) {
        if (expr[i] == '(') ++depth;
        else if (expr[i] == ')') --depth;
        if (depth > 0) ++i;
      }
      std::string_view rawArg = expr.substr(argStart, i - argStart);
      if (i < expr.size() && expr[i] == ')') ++i;

      auto trimArg = [](std::string_view sv) {
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
        return sv;
      };

      if (ident == "attr") {
        std::string_view attrName = trimArg(rawArg);
        if (!attrName.empty()) out += el.getAttribute(attrName);
      } else if (ident == "counter") {
        size_t comma = rawArg.find(',');
        std::string cname(trimArg(comma == std::string_view::npos
                                      ? rawArg
                                      : rawArg.substr(0, comma)));
        std::string_view cstyle = (comma == std::string_view::npos)
                                      ? std::string_view("decimal")
                                      : trimArg(rawArg.substr(comma + 1));
        int32_t val = 0;
        if (auto it = counters.find(cname); it != counters.end()) val = it->second;
        out += FormatCounterValue(val, cstyle);
      }
    } else if (ident == "open-quote") {
      out += "\"";
    } else if (ident == "close-quote") {
      out += "\"";
    }
  }
  return out;
}

std::unique_ptr<LayoutBox> BuildPseudoElementBox(
    const style::values::computed::ComputedValues& pstyle,
    const dom::Element& originatingEl,
    const std::unordered_map<std::string, int32_t>& counters) {
  if (!pstyle.has_content || pstyle.display == Display::None) return nullptr;
  std::string generated = ResolveCssContent(pstyle.content, originatingEl, counters);

  auto box = std::make_unique<LayoutBox>();
  box->node = nullptr;
  box->style = pstyle;
  switch (pstyle.display) {
    case Display::Block:
      box->kind = BoxKind::Block;
      break;
    case Display::InlineBlock:
      box->kind = BoxKind::InlineBlock;
      break;
    case Display::Flex:
    case Display::InlineFlex:
      box->kind = BoxKind::Flex;
      break;
    case Display::Grid:
    case Display::InlineGrid:
      box->kind = BoxKind::Grid;
      break;
    default:
      box->kind = BoxKind::Inline;
      break;
  }
  FillBoxEdges(*box);

  if (!generated.empty()) {
    auto textBox = std::make_unique<LayoutBox>();
    textBox->kind = BoxKind::Text;
    textBox->node = nullptr;
    textBox->style = pstyle;
    textBox->style.position = Position::Static;
    textBox->rawText = std::move(generated);
    box->children.push_back(std::move(textBox));
  }
  return box;
}

}  // namespace

//-----------------------------------------------------------------------------
// Построение дерева фреймов (Frame Tree)
//-----------------------------------------------------------------------------

std::unique_ptr<LayoutBox> PresShell::BuildFrameTree(
    dom::Node& node, const style::values::computed::ComputedValues& parentStyle,
    std::unordered_map<std::string, int32_t>& counters) {
  if (node.nodeType() == dom::NodeType::Text) {
    const auto& txt = static_cast<const dom::Text&>(node);
    std::string collapsed = CollapseWhitespace(txt.data(), parentStyle.white_space);
    if (collapsed.empty() || IsAllWhitespace(collapsed)) return nullptr;
    auto box = std::make_unique<LayoutBox>();
    box->kind = BoxKind::Text;
    box->node = &node;
    box->style = parentStyle;
    box->style.position = Position::Static;
    box->rawText = std::move(collapsed);
    return box;
  }

  if (node.nodeType() != dom::NodeType::Element) return nullptr;
  auto& el = static_cast<dom::Element&>(node);
  if (el.computedStyle.display == Display::None) return nullptr;
  const std::string& tag = el.localName();
  if (tag == "head" || tag == "style" || tag == "script" || tag == "meta" ||
      tag == "link" || tag == "title") {
    return nullptr;
  }

  auto box = std::make_unique<LayoutBox>();
  box->node = &el;
  box->style = el.computedStyle;
  box->hitTag = mNextHitTag++;
  mTagToElement[box->hitTag] = &el;

  if (tag == "canvas") {
    box->kind = BoxKind::Canvas;
  } else if (tag == "img") {
    box->kind = BoxKind::Image;
  } else if (tag == "svg") {
    box->kind = BoxKind::Svg;
    return box;
  } else if (tag == "input" || tag == "textarea" || tag == "select") {
    box->kind = BoxKind::FormControl;
  } else if (tag == "hr") {
    box->kind = BoxKind::HorizontalRule;
  } else {
    switch (el.computedStyle.display) {
      case Display::Flex:
      case Display::InlineFlex:
        box->kind = BoxKind::Flex;
        break;
      case Display::Grid:
      case Display::InlineGrid:
        box->kind = BoxKind::Grid;
        break;
      case Display::Table:
        box->kind = BoxKind::Table;
        break;
      case Display::TableRow:
        box->kind = BoxKind::TableRow;
        break;
      case Display::TableCell:
        box->kind = BoxKind::TableCell;
        break;
      case Display::Inline:
        box->kind = BoxKind::Inline;
        break;
      case Display::InlineBlock:
        box->kind = BoxKind::InlineBlock;
        break;
      default:
        box->kind = BoxKind::Block;
        break;
    }
  }

  FillBoxEdges(*box);

  // Вычисляем маркер списка для display: list-item (<ul> / <ol> / <li>)
  if (el.computedStyle.display == Display::ListItem &&
      el.computedStyle.list_style_type != "none") {
    const std::string& lst = el.computedStyle.list_style_type;
    bool ordered = (lst == "decimal");
    if (!ordered && el.parentElement() && el.parentElement()->localName() == "ol" &&
        (lst.empty() || lst == "disc")) {
      ordered = true;
    }
    if (ordered) {
      int idx = 1;
      if (el.parentElement()) {
        for (const auto& sib : el.parentElement()->childNodes()) {
          if (sib.get() == &el) break;
          if (sib->nodeType() == dom::NodeType::Element &&
              static_cast<const dom::Element*>(sib.get())->localName() == "li") {
            ++idx;
          }
        }
      }
      box->listMarker = std::to_string(idx) + ".";
    } else if (lst == "circle") {
      box->listMarker = "o";
    } else if (lst == "square") {
      box->listMarker = "#";
    } else {
      box->listMarker = "*";
    }
  }

  // Применяем CSS-счётчики (counter-reset и counter-increment) на элементе
  if (!el.computedStyle.counter_reset.empty()) {
    ApplyCounterDirectives(el.computedStyle.counter_reset, true, counters);
  }
  if (!el.computedStyle.counter_increment.empty()) {
    ApplyCounterDirectives(el.computedStyle.counter_increment, false, counters);
  }

  // Сгенерированный псевдоэлемент ::before вставляется первым дочерним фреймом
  if (el.beforeStyle.has_value()) {
    auto beforeCounters = counters;
    if (!el.beforeStyle->counter_reset.empty()) {
      ApplyCounterDirectives(el.beforeStyle->counter_reset, true, beforeCounters);
    }
    if (!el.beforeStyle->counter_increment.empty()) {
      ApplyCounterDirectives(el.beforeStyle->counter_increment, false, counters);
      beforeCounters = counters;
    }
    if (auto beforeBox = BuildPseudoElementBox(*el.beforeStyle, el, beforeCounters)) {
      box->children.push_back(std::move(beforeBox));
    }
  }

  // Для дочерних узлов сохраняем область видимости сброшенных счётчиков
  auto childCounters = counters;
  for (const auto& ch : el.childNodes()) {
    auto childBox = BuildFrameTree(*ch, box->style, childCounters);
    if (childBox) box->children.push_back(std::move(childBox));
  }
  // Распространяем инкременты счётчиков, не сброшенных внутри этого элемента
  for (const auto& [k, v] : childCounters) {
    if (el.computedStyle.counter_reset.find(k) == std::string::npos) {
      counters[k] = v;
    }
  }

  // Сгенерированный псевдоэлемент ::after вставляется последним дочерним фреймом
  if (el.afterStyle.has_value()) {
    auto afterCounters = counters;
    if (!el.afterStyle->counter_increment.empty()) {
      ApplyCounterDirectives(el.afterStyle->counter_increment, false, counters);
      afterCounters = counters;
    }
    if (auto afterBox = BuildPseudoElementBox(*el.afterStyle, el, afterCounters)) {
      box->children.push_back(std::move(afterBox));
    }
  }

  return box;
}

void PresShell::ShiftSubtree(LayoutBox& box, float dx, float dy) {
  if (dx == 0.0f && dy == 0.0f) return;
  box.contentBox.x += dx;
  box.contentBox.y += dy;
  for (auto& ln : box.lines) {
    ln.x += dx;
    ln.y += dy;
  }
  for (auto& ch : box.children) {
    ShiftSubtree(*ch, dx, dy);
  }
}

//-----------------------------------------------------------------------------
// Перенос текста (LineLayout)
//-----------------------------------------------------------------------------

void PresShell::LayoutText(LayoutBox& box, float maxWidth, float originX,
                           float originY) {
  box.lines.clear();
  float fontSize = box.style.font_size;
  float fontWeight = box.style.font_weight;
  float lineH = box.style.line_height_normal ? (fontSize * 1.25f) : box.style.line_height;
  float availW = std::max(fontSize, maxWidth);

  // Разбиваем на слова для мягкого переноса
  std::vector<std::string> words;
  std::string cur;
  for (char c : box.rawText) {
    if (c == '\n') {
      if (!cur.empty()) { words.push_back(cur); cur.clear(); }
      words.push_back("\n");
    } else if (c == ' ') {
      if (!cur.empty()) { words.push_back(cur); cur.clear(); }
    } else {
      cur.push_back(c);
    }
  }
  if (!cur.empty()) words.push_back(cur);

  std::string lineStr;
  float y = originY;
  float maxLineW = 0.0f;

  auto flushLine = [&]() {
    if (lineStr.empty()) return;
    auto sz = webrender::swgl::MeasureText(lineStr, fontSize, fontWeight);
    // CSS text-overflow: ellipsis при white-space: nowrap и переполнении контейнера
    if (box.style.white_space == WhiteSpace::NoWrap &&
        box.style.text_overflow == "ellipsis" && sz.width > availW && availW > 0.0f) {
      std::string cut = lineStr;
      while (cut.size() > 1) {
        cut.pop_back();
        std::string trial = cut + "...";
        auto tsz = webrender::swgl::MeasureText(trial, fontSize, fontWeight);
        if (tsz.width <= availW) {
          lineStr = std::move(trial);
          sz = tsz;
          break;
        }
      }
      if (lineStr.size() < 3 || lineStr.compare(lineStr.size() - 3, 3, "...") != 0) {
        lineStr = "...";
        sz = webrender::swgl::MeasureText(lineStr, fontSize, fontWeight);
      }
    }
    float x = originX;
    if (box.style.text_align == TextAlign::Center && sz.width < availW) {
      x += (availW - sz.width) * 0.5f;
    } else if ((box.style.text_align == TextAlign::Right ||
                box.style.text_align == TextAlign::End) &&
               sz.width < availW) {
      x += (availW - sz.width);
    }
    box.lines.push_back({lineStr, x, y, sz.width, lineH});
    maxLineW = std::max(maxLineW, sz.width);
    y += lineH;
    lineStr.clear();
  };

  for (const auto& w : words) {
    if (w == "\n") {
      flushLine();
      continue;
    }
    std::string candidate = lineStr.empty() ? w : (lineStr + " " + w);
    float candW = webrender::swgl::MeasureText(candidate, fontSize, fontWeight).width;
    if (!lineStr.empty() && candW > availW &&
        box.style.white_space != WhiteSpace::NoWrap) {
      flushLine();
      lineStr = w;
    } else {
      lineStr = std::move(candidate);
    }
  }
  flushLine();

  box.contentBox = {originX, originY, maxLineW,
                    static_cast<float>(box.lines.size()) * lineH};
}

//-----------------------------------------------------------------------------
// Block Formatting Context (с margin collapsing и margin: auto центрированием)
//-----------------------------------------------------------------------------

void PresShell::LayoutBlock(LayoutBox& box, float containingW,
                            float containingH, float originX, float originY) {
  const auto& s = box.style;

  if (box.kind == BoxKind::Text) {
    LayoutText(box, containingW, originX, originY);
    return;
  }

  if (box.kind == BoxKind::Canvas) {
    auto* el = static_cast<dom::Element*>(box.node);
    auto* ctx = el->getContext2D();
    float w = !s.width.is_auto
                  ? ResolveSpecifiedWidth(box, containingW, mViewportW, mViewportH)
                  : static_cast<float>(ctx->width());
    float h = !s.height.is_auto
                  ? ResolveSpecifiedHeight(box, containingH, mViewportW, mViewportH)
                  : static_cast<float>(ctx->height());
    box.contentBox = {originX + box.margin.left + box.border.left + box.padding.left,
                      originY + box.margin.top + box.border.top + box.padding.top,
                      w, h};
    return;
  }

  if (box.kind == BoxKind::HorizontalRule) {
    float w = !s.width.is_auto
                  ? ResolveSpecifiedWidth(box, containingW, mViewportW, mViewportH)
                  : std::max(0.0f, containingW - box.margin.left - box.margin.right);
    float h = !s.height.is_auto
                  ? ResolveSpecifiedHeight(box, containingH, mViewportW, mViewportH)
                  : 2.0f;
    box.contentBox = {originX + box.margin.left + box.border.left + box.padding.left,
                      originY + box.margin.top + box.border.top + box.padding.top,
                      w, h};
    return;
  }

  if (box.kind == BoxKind::FormControl) {
    auto* el = static_cast<dom::Element*>(box.node);
    const std::string& tag = el->localName();
    std::string type = el->getAttribute("type");
    for (auto& c : type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    float defW = 160.0f;
    float defH = 26.0f;
    if (tag == "textarea") {
      defW = 240.0f;
      defH = 64.0f;
    } else if (type == "checkbox" || type == "radio") {
      defW = 16.0f;
      defH = 16.0f;
    } else if (type == "hidden") {
      defW = 0.0f;
      defH = 0.0f;
    }
    float w = !s.width.is_auto
                  ? ResolveSpecifiedWidth(box, containingW, mViewportW, mViewportH)
                  : defW;
    float h = !s.height.is_auto
                  ? ResolveSpecifiedHeight(box, containingH, mViewportW, mViewportH)
                  : defH;
    box.contentBox = {originX + box.margin.left + box.border.left + box.padding.left,
                      originY + box.margin.top + box.border.top + box.padding.top,
                      w, h};
    return;
  }

  if (box.kind == BoxKind::Svg) {
    auto* el = static_cast<dom::Element*>(box.node);
    float natW = 300.0f, natH = 150.0f;
    svg::ResolveSvgIntrinsicSize(*el, natW, natH);
    float w = !s.width.is_auto
                  ? ResolveSpecifiedWidth(box, containingW, mViewportW, mViewportH)
                  : natW;
    float h = !s.height.is_auto
                  ? ResolveSpecifiedHeight(box, containingH, mViewportW, mViewportH)
                  : natH;
    box.contentBox = {originX + box.margin.left + box.border.left + box.padding.left,
                      originY + box.margin.top + box.border.top + box.padding.top,
                      w, h};
    return;
  }

  if (box.kind == BoxKind::Image) {
    auto* el = static_cast<dom::Element*>(box.node);
    float natW = static_cast<float>(el->decodedImageWidth);
    float natH = static_cast<float>(el->decodedImageHeight);
    float attrW = 0.0f;
    float attrH = 0.0f;
    if (auto ws = el->getAttribute("width"); !ws.empty()) {
      attrW = std::max(0.0f, std::strtof(ws.c_str(), nullptr));
    }
    if (auto hs = el->getAttribute("height"); !hs.empty()) {
      attrH = std::max(0.0f, std::strtof(hs.c_str(), nullptr));
    }
    bool hasW = !s.width.is_auto || attrW > 0.0f;
    bool hasH = !s.height.is_auto || attrH > 0.0f;
    float w = !s.width.is_auto
                  ? ResolveSpecifiedWidth(box, containingW, mViewportW, mViewportH)
                  : (attrW > 0.0f ? attrW : natW);
    float h = !s.height.is_auto
                  ? ResolveSpecifiedHeight(box, containingH, mViewportW, mViewportH)
                  : (attrH > 0.0f ? attrH : natH);
    if (hasW && !hasH && natW > 0.0f && natH > 0.0f) {
      h = w * (natH / natW);
    } else if (!hasW && hasH && natW > 0.0f && natH > 0.0f) {
      w = h * (natW / natH);
    }
    box.contentBox = {originX + box.margin.left + box.border.left + box.padding.left,
                      originY + box.margin.top + box.border.top + box.padding.top,
                      w, h};
    return;
  }

  // Ширина блока
  float horizChrome = box.margin.left + box.margin.right + box.border.left +
                      box.border.right + box.padding.left + box.padding.right;
  float contentW = 0.0f;
  if (!s.width.is_auto) {
    contentW = ResolveSpecifiedWidth(box, containingW, mViewportW, mViewportH);
    // Горизонтальное центрирование через margin: 0 auto
    float freeSpace = std::max(0.0f, containingW - (contentW + box.border.left +
                                                    box.border.right + box.padding.left +
                                                    box.padding.right));
    if (s.margin_left_auto && s.margin_right_auto) {
      box.margin.left = freeSpace * 0.5f;
      box.margin.right = freeSpace * 0.5f;
    } else if (s.margin_left_auto) {
      box.margin.left = std::max(0.0f, freeSpace - box.margin.right);
    } else if (s.margin_right_auto) {
      box.margin.right = std::max(0.0f, freeSpace - box.margin.left);
    }
  } else {
    contentW = std::max(0.0f, containingW - horizChrome);
  }

  float contentX = originX + box.margin.left + box.border.left + box.padding.left;
  float contentY = originY + box.margin.top + box.border.top + box.padding.top;
  box.contentBox.x = contentX;
  box.contentBox.y = contentY;
  box.contentBox.width = contentW;

  // Делегируем специализированным алгоритмам (Flex, Grid, Table)
  if (box.kind == BoxKind::Flex) {
    LayoutFlex(box, containingW, containingH, originX, originY);
    return;
  }
  if (box.kind == BoxKind::Grid) {
    LayoutGrid(box, containingW, containingH, originX, originY);
    return;
  }
  if (box.kind == BoxKind::Table) {
    LayoutTable(box, containingW, containingH, originX, originY);
    return;
  }

  // Раскладка детей в потоке с margin collapsing между соседними блоками
  // и горизонтальным потоком для inline/inline-block элементов.
  float curY = contentY;
  float inlineX = contentX;
  float inlineRowH = 0.0f;
  float prevMarginBottom = 0.0f;
  bool hasPrevBlock = false;

  auto flushInlineRow = [&]() {
    if (inlineRowH > 0.0f) {
      curY += inlineRowH;
      inlineX = contentX;
      inlineRowH = 0.0f;
    }
  };

  for (auto& ch : box.children) {
    if (ch->isOutOfFlow()) continue;

    bool isInlineFlow = (ch->kind == BoxKind::Inline ||
                         ch->kind == BoxKind::InlineBlock ||
                         ch->kind == BoxKind::Text);
    if (isInlineFlow) {
      if (ch->kind == BoxKind::Text) {
        LayoutText(*ch, std::max(1.0f, contentX + contentW - inlineX), inlineX, curY);
      } else {
        float avail = std::max(1.0f, contentX + contentW - inlineX);
        LayoutBlock(*ch, avail, containingH, inlineX, curY);
        if (ch->style.width.is_auto && !ch->children.empty()) {
          // Ужимаем inline-элемент до ширины его содержимого (shrink-to-fit)
          float maxR = ch->contentBox.x;
          for (const auto& gc : ch->children) {
            maxR = std::max(maxR, gc->marginBox().right());
          }
          ch->contentBox.width = std::max(0.0f, maxR - ch->contentBox.x);
        }
      }
      Rect mb = ch->marginBox();
      if (inlineX > contentX && inlineX + mb.width > contentX + contentW) {
        flushInlineRow();
        ShiftSubtree(*ch, contentX - mb.x, curY - mb.y);
        mb = ch->marginBox();
      }
      inlineX += mb.width;
      inlineRowH = std::max(inlineRowH, mb.height);
      hasPrevBlock = false;
      prevMarginBottom = 0.0f;
    } else {
      flushInlineRow();
      // Схлопывание вертикальных отступов (CSS2 §8.3.1 Margin Collapsing)
      float collapsedDelta = 0.0f;
      if (hasPrevBlock && ch->margin.top > 0.0f && prevMarginBottom > 0.0f) {
        collapsedDelta = std::min(prevMarginBottom, ch->margin.top);
      }
      LayoutBlock(*ch, contentW, containingH, contentX, curY - collapsedDelta);
      Rect mb = ch->marginBox();
      curY = mb.bottom();
      prevMarginBottom = ch->margin.bottom;
      hasPrevBlock = true;
    }
  }
  flushInlineRow();

  float autoHeight = std::max(0.0f, curY - contentY);
  if (!s.height.is_auto) {
    box.contentBox.height =
        ResolveSpecifiedHeight(box, containingH, mViewportW, mViewportH);
  } else if (s.aspect_ratio > 0.0f && box.contentBox.width > 0.0f) {
    box.contentBox.height = std::max(autoHeight, box.contentBox.width / s.aspect_ratio);
  } else {
    box.contentBox.height = autoHeight;
  }

  // Применяем relative-смещение (top/left/right/bottom)
  if (s.position == Position::Relative) {
    float dx = s.left.value_or(s.right.has_value() ? -(*s.right) : 0.0f);
    float dy = s.top.value_or(s.bottom.has_value() ? -(*s.bottom) : 0.0f);
    ShiftSubtree(box, dx, dy);
  }
}

//-----------------------------------------------------------------------------
// CSS Flexible Box Layout (nsFlexContainerFrame)
//-----------------------------------------------------------------------------

void PresShell::LayoutFlex(LayoutBox& box, float containingW, float containingH,
                           float originX, float originY) {
  const auto& s = box.style;
  bool isRow = (s.flex_direction == FlexDirection::Row ||
                s.flex_direction == FlexDirection::RowReverse);
  bool isReverse = (s.flex_direction == FlexDirection::RowReverse ||
                    s.flex_direction == FlexDirection::ColumnReverse);
  float mainGap = isRow ? s.column_gap : s.row_gap;
  float crossGap = isRow ? s.row_gap : s.column_gap;

  float contentX = box.contentBox.x;
  float contentY = box.contentBox.y;
  float containerMain = isRow ? box.contentBox.width
                              : (!s.height.is_auto
                                     ? ResolveSpecifiedHeight(box, containingH, mViewportW, mViewportH)
                                     : containingH);

  // Собираем in-flow детей и сортируем стабильно по CSS order
  std::vector<LayoutBox*> items;
  for (auto& ch : box.children) {
    if (!ch->isOutOfFlow()) items.push_back(ch.get());
  }
  std::stable_sort(items.begin(), items.end(), [](const LayoutBox* a, const LayoutBox* b) {
    return a->style.order < b->style.order;
  });
  if (isReverse) std::reverse(items.begin(), items.end());

  struct FlexItemInfo {
    LayoutBox* item;
    float baseMain;
    float finalMain;
    float crossSize;
    float grow;
    float shrink;
  };

  // Первый проход: вычисляем гипотетические размеры каждого flex-элемента
  std::vector<FlexItemInfo> infos;
  infos.reserve(items.size());
  for (LayoutBox* it : items) {
    float basis = 0.0f;
    if (!it->style.flex_basis.is_auto) {
      basis = it->style.flex_basis.resolve(containerMain, it->style.font_size,
                                           16.0f, mViewportW, mViewportH);
    } else if (isRow && !it->style.width.is_auto) {
      basis = ResolveSpecifiedWidth(*it, box.contentBox.width, mViewportW, mViewportH) +
              it->padding.left + it->padding.right + it->border.left + it->border.right;
    } else if (!isRow && !it->style.height.is_auto) {
      basis = ResolveSpecifiedHeight(*it, containerMain, mViewportW, mViewportH) +
              it->padding.top + it->padding.bottom + it->border.top + it->border.bottom;
    } else {
      // Временная раскладка для получения естественного размера
      LayoutBlock(*it, box.contentBox.width, containingH, contentX, contentY);
      if (it->kind == BoxKind::Text || it->kind == BoxKind::Image ||
          it->kind == BoxKind::Canvas || it->kind == BoxKind::FormControl ||
          it->kind == BoxKind::HorizontalRule) {
        Rect bb = it->borderBox();
        basis = isRow ? bb.width : bb.height;
      } else {
        float naturalW = 0.0f;
        for (const auto& gc : it->children) {
          naturalW = std::max(naturalW, gc->marginBox().right() - it->contentBox.x);
        }
        if (isRow && it->style.width.is_auto) {
          basis = naturalW + it->padding.left + it->padding.right +
                  it->border.left + it->border.right;
        } else {
          Rect bb = it->borderBox();
          basis = isRow ? bb.width : bb.height;
        }
      }
    }
    float marginMain = isRow ? (it->margin.left + it->margin.right)
                             : (it->margin.top + it->margin.bottom);
    infos.push_back({it, basis + marginMain, basis + marginMain, 0.0f,
                     it->style.flex_grow, it->style.flex_shrink});
  }

  // Разбивка на flex-линии (если flex-wrap: wrap)
  std::vector<std::vector<size_t>> lines;
  if (s.flex_wrap == FlexWrap::NoWrap || infos.empty()) {
    std::vector<size_t> all;
    for (size_t i = 0; i < infos.size(); ++i) all.push_back(i);
    if (!all.empty()) lines.push_back(std::move(all));
  } else {
    std::vector<size_t> curLine;
    float lineSum = 0.0f;
    for (size_t i = 0; i < infos.size(); ++i) {
      float add = infos[i].baseMain + (curLine.empty() ? 0.0f : mainGap);
      if (!curLine.empty() && lineSum + add > containerMain) {
        lines.push_back(std::move(curLine));
        curLine.clear();
        lineSum = 0.0f;
      }
      if (!curLine.empty()) lineSum += mainGap;
      curLine.push_back(i);
      lineSum += infos[i].baseMain;
    }
    if (!curLine.empty()) lines.push_back(std::move(curLine));
    if (s.flex_wrap == FlexWrap::WrapReverse) {
      std::reverse(lines.begin(), lines.end());
    }
  }

  // Определяем заданный поперечный размер контейнера (W3C CSS Flexbox §9.4)
  bool hasDefiniteCross = isRow ? !s.height.is_auto : true;
  float definiteCross =
      isRow ? (!s.height.is_auto
                   ? ResolveSpecifiedHeight(box, containingH, mViewportW, mViewportH)
                   : 0.0f)
            : box.contentBox.width;

  float crossCursor = isRow ? contentY : contentX;
  float totalCross = 0.0f;
  std::vector<float> lineCrossSizes(lines.size(), 0.0f);

  for (size_t li = 0; li < lines.size(); ++li) {
    const auto& line = lines[li];
    float usedMain = mainGap * static_cast<float>(line.size() > 1 ? line.size() - 1 : 0);
    float totalGrow = 0.0f;
    float totalScaledShrink = 0.0f;
    for (size_t idx : line) {
      usedMain += infos[idx].baseMain;
      totalGrow += infos[idx].grow;
      totalScaledShrink += infos[idx].shrink * std::max(1.0f, infos[idx].baseMain);
    }

    float freeSpace = containerMain - usedMain;
    if (freeSpace > 0.0f && totalGrow > 0.0f) {
      for (size_t idx : line) {
        infos[idx].finalMain = infos[idx].baseMain + freeSpace * (infos[idx].grow / totalGrow);
      }
      freeSpace = 0.0f;
    } else if (freeSpace < 0.0f && totalScaledShrink > 0.0f) {
      for (size_t idx : line) {
        float scaled = infos[idx].shrink * std::max(1.0f, infos[idx].baseMain);
        infos[idx].finalMain =
            std::max(0.0f, infos[idx].baseMain + freeSpace * (scaled / totalScaledShrink));
      }
      freeSpace = 0.0f;
    }

    // Расчёт justify-content
    float startOffset = 0.0f;
    float extraBetween = 0.0f;
    if (freeSpace > 0.0f) {
      switch (s.justify_content) {
        case JustifyContent::Center:
          startOffset = freeSpace * 0.5f;
          break;
        case JustifyContent::FlexEnd:
          startOffset = freeSpace;
          break;
        case JustifyContent::SpaceBetween:
          if (line.size() > 1) extraBetween = freeSpace / static_cast<float>(line.size() - 1);
          break;
        case JustifyContent::SpaceAround:
          extraBetween = freeSpace / static_cast<float>(line.size());
          startOffset = extraBetween * 0.5f;
          break;
        case JustifyContent::SpaceEvenly:
          extraBetween = freeSpace / static_cast<float>(line.size() + 1);
          startOffset = extraBetween;
          break;
        default:
          break;
      }
    }

    // Второй проход: раскладка каждого элемента с финальным main-размером
    float mainCursor = (isRow ? contentX : contentY) + startOffset;
    float lineCrossMax = 0.0f;

    for (size_t idx : line) {
      LayoutBox* it = infos[idx].item;
      float targetMain = infos[idx].finalMain;
      if (isRow) {
        auto savedW = it->style.width;
        float innerW = std::max(0.0f, targetMain - it->margin.left - it->margin.right -
                                          it->border.left - it->border.right -
                                          it->padding.left - it->padding.right);
        it->style.width = style::values::specified::LengthPercentage::px(innerW);
        if (it->style.box_sizing == BoxSizing::BorderBox) {
          it->style.width = style::values::specified::LengthPercentage::px(
              std::max(0.0f, targetMain - it->margin.left - it->margin.right));
        }
        LayoutBlock(*it, targetMain, containingH, mainCursor, crossCursor);
        it->style.width = savedW;
        infos[idx].crossSize = it->marginBox().height;
      } else {
        auto savedH = it->style.height;
        if (infos[idx].grow > 0.0f || !it->style.flex_basis.is_auto) {
          float innerH = std::max(0.0f, targetMain - it->margin.top - it->margin.bottom -
                                            it->border.top - it->border.bottom -
                                            it->padding.top - it->padding.bottom);
          it->style.height = style::values::specified::LengthPercentage::px(innerH);
        }
        LayoutBlock(*it, box.contentBox.width, targetMain, crossCursor, mainCursor);
        it->style.height = savedH;
        infos[idx].crossSize = it->marginBox().width;
      }
      lineCrossMax = std::max(lineCrossMax, infos[idx].crossSize);
      mainCursor += targetMain + mainGap + extraBetween;
    }

    // По W3C CSS Flexbox §9.4: в однострочном контейнере с заданным cross-размером
    // поперечный размер единственной линии равен definiteCross!
    if (lines.size() == 1 && hasDefiniteCross && definiteCross > lineCrossMax) {
      lineCrossMax = definiteCross;
    }
    lineCrossSizes[li] = lineCrossMax;

    // Выравнивание по поперечной оси (align-items / align-self)
    for (size_t idx : line) {
      LayoutBox* it = infos[idx].item;
      AlignItems align = it->style.align_self.value_or(s.align_items);
      float diff = std::max(0.0f, lineCrossMax - infos[idx].crossSize);
      if (align == AlignItems::Center && diff > 0.0f) {
        ShiftSubtree(*it, isRow ? 0.0f : diff * 0.5f, isRow ? diff * 0.5f : 0.0f);
      } else if (align == AlignItems::FlexEnd && diff > 0.0f) {
        ShiftSubtree(*it, isRow ? 0.0f : diff, isRow ? diff : 0.0f);
      } else if (align == AlignItems::Stretch && diff > 0.0f) {
        if (isRow && it->style.height.is_auto) it->contentBox.height += diff;
        if (!isRow && it->style.width.is_auto) it->contentBox.width += diff;
      }
    }

    crossCursor += lineCrossMax + (li + 1 < lines.size() ? crossGap : 0.0f);
    totalCross += lineCrossMax + (li + 1 < lines.size() ? crossGap : 0.0f);
  }

  // Многострочное выравнивание align-content (W3C CSS Flexbox §9.4)
  if (lines.size() > 1 && hasDefiniteCross && definiteCross > totalCross) {
    float freeCross = definiteCross - totalCross;
    float startShift = 0.0f;
    float extraBetween = 0.0f;
    switch (s.align_content) {
      case AlignContent::Center:
        startShift = freeCross * 0.5f;
        break;
      case AlignContent::FlexEnd:
        startShift = freeCross;
        break;
      case AlignContent::SpaceBetween:
        extraBetween = freeCross / static_cast<float>(lines.size() - 1);
        break;
      case AlignContent::SpaceAround:
        extraBetween = freeCross / static_cast<float>(lines.size());
        startShift = extraBetween * 0.5f;
        break;
      case AlignContent::SpaceEvenly:
        extraBetween = freeCross / static_cast<float>(lines.size() + 1);
        startShift = extraBetween;
        break;
      default:
        break;
    }
    if (startShift > 0.0f || extraBetween > 0.0f) {
      for (size_t li = 0; li < lines.size(); ++li) {
        float delta = startShift + extraBetween * static_cast<float>(li);
        for (size_t idx : lines[li]) {
          ShiftSubtree(*infos[idx].item, isRow ? 0.0f : delta, isRow ? delta : 0.0f);
        }
      }
    }
  }

  if (!s.height.is_auto) {
    box.contentBox.height =
        ResolveSpecifiedHeight(box, containingH, mViewportW, mViewportH);
  } else {
    float maxBottom = contentY;
    for (const auto* it : items) {
      maxBottom = std::max(maxBottom, it->marginBox().bottom());
    }
    box.contentBox.height = std::max(isRow ? totalCross : 0.0f, maxBottom - contentY);
  }
  (void)containingW;
  (void)originX;
  (void)originY;
}

//-----------------------------------------------------------------------------
// CSS Grid Layout (nsGridContainerFrame)
//-----------------------------------------------------------------------------

void PresShell::LayoutGrid(LayoutBox& box, float containingW, float containingH,
                           float originX, float originY) {
  const auto& s = box.style;
  float contentX = box.contentBox.x;
  float contentY = box.contentBox.y;
  float availW = box.contentBox.width;
  float colGap = s.column_gap;
  float rowGap = s.row_gap;

  std::vector<LayoutBox*> items;
  for (auto& ch : box.children) {
    if (!ch->isOutOfFlow()) items.push_back(ch.get());
  }

  // Разрешаем ширины колонок (px, %, fr, auto, minmax)
  size_t numCols = std::max<size_t>(1, s.grid_template_columns.size());
  std::vector<float> colWidths(numCols, 0.0f);
  float totalGapW = colGap * static_cast<float>(numCols > 1 ? numCols - 1 : 0);
  float fixedW = 0.0f;
  float totalFr = 0.0f;

  if (s.grid_template_columns.empty()) {
    colWidths[0] = availW;
  } else {
    for (size_t c = 0; c < numCols; ++c) {
      const auto& tr = s.grid_template_columns[c];
      switch (tr.kind) {
        case style::values::computed::GridTrack::Kind::Px:
          colWidths[c] = tr.value;
          fixedW += tr.value;
          break;
        case style::values::computed::GridTrack::Kind::Percent:
          colWidths[c] = availW * tr.value / 100.0f;
          fixedW += colWidths[c];
          break;
        case style::values::computed::GridTrack::Kind::Fr:
          totalFr += tr.value;
          break;
        case style::values::computed::GridTrack::Kind::MinMax:
          colWidths[c] = tr.min_px;
          fixedW += tr.min_px;
          totalFr += std::max(1.0f, tr.max_val);
          break;
        case style::values::computed::GridTrack::Kind::Auto:
          totalFr += 1.0f;
          break;
      }
    }
    float remW = std::max(0.0f, availW - totalGapW - fixedW);
    if (totalFr > 0.0f) {
      for (size_t c = 0; c < numCols; ++c) {
        const auto& tr = s.grid_template_columns[c];
        if (tr.kind == style::values::computed::GridTrack::Kind::Fr) {
          colWidths[c] = remW * (tr.value / totalFr);
        } else if (tr.kind == style::values::computed::GridTrack::Kind::Auto) {
          colWidths[c] = remW * (1.0f / totalFr);
        } else if (tr.kind == style::values::computed::GridTrack::Kind::MinMax) {
          colWidths[c] += remW * (std::max(1.0f, tr.max_val) / totalFr);
        }
      }
    }
  }

  std::vector<float> colX(numCols, contentX);
  for (size_t c = 1; c < numCols; ++c) {
    colX[c] = colX[c - 1] + colWidths[c - 1] + colGap;
  }

  // Авто-размещение и явные grid-column / grid-row (с поддержкой span и -1)
  size_t numRows = std::max<size_t>(
      s.grid_template_rows.size(),
      (items.size() + numCols - 1) / numCols);
  std::vector<float> rowHeights(std::max<size_t>(1, numRows), 0.0f);
  float containerGridH = !s.height.is_auto
                             ? ResolveSpecifiedHeight(box, containingH, mViewportW, mViewportH)
                             : 0.0f;
  if (!s.grid_template_rows.empty()) {
    float fixedRowH = 0.0f;
    float totalRowFr = 0.0f;
    for (size_t r = 0; r < s.grid_template_rows.size(); ++r) {
      const auto& tr = s.grid_template_rows[r];
      if (tr.kind == style::values::computed::GridTrack::Kind::Px) {
        rowHeights[r] = tr.value;
        fixedRowH += tr.value;
      } else if (tr.kind == style::values::computed::GridTrack::Kind::Percent && containerGridH > 0.0f) {
        rowHeights[r] = containerGridH * tr.value / 100.0f;
        fixedRowH += rowHeights[r];
      } else if (tr.kind == style::values::computed::GridTrack::Kind::Fr) {
        totalRowFr += tr.value;
      } else if (tr.kind == style::values::computed::GridTrack::Kind::MinMax) {
        rowHeights[r] = tr.min_px;
        fixedRowH += tr.min_px;
        totalRowFr += std::max(1.0f, tr.max_val);
      }
    }
    if (containerGridH > 0.0f && totalRowFr > 0.0f) {
      float gapsH = rowGap * static_cast<float>(s.grid_template_rows.size() > 1
                                                    ? s.grid_template_rows.size() - 1
                                                    : 0);
      float remH = std::max(0.0f, containerGridH - gapsH - fixedRowH);
      for (size_t r = 0; r < s.grid_template_rows.size(); ++r) {
        const auto& tr = s.grid_template_rows[r];
        if (tr.kind == style::values::computed::GridTrack::Kind::Fr) {
          rowHeights[r] = remH * (tr.value / totalRowFr);
        } else if (tr.kind == style::values::computed::GridTrack::Kind::MinMax) {
          rowHeights[r] += remH * (std::max(1.0f, tr.max_val) / totalRowFr);
        }
      }
    }
  }

  struct Placement {
    LayoutBox* item;
    size_t colStart;
    size_t colSpan;
    size_t rowStart;
    size_t rowSpan;
  };
  std::vector<Placement> placed;
  size_t cursor = 0;
  for (LayoutBox* it : items) {
    size_t c0 = (it->style.grid_column_start > 0)
                    ? static_cast<size_t>(it->style.grid_column_start - 1)
                    : (cursor % numCols);
    c0 = std::min(c0, numCols - 1);
    size_t cSpan = 1;
    if (it->style.grid_column_span > 0) {
      cSpan = static_cast<size_t>(it->style.grid_column_span);
    } else if (it->style.grid_column_end < 0) {
      int32_t endLine = static_cast<int32_t>(numCols) + 2 + it->style.grid_column_end;
      int32_t startLine = static_cast<int32_t>(c0) + 1;
      if (endLine > startLine) cSpan = static_cast<size_t>(endLine - startLine);
    } else if (it->style.grid_column_end > it->style.grid_column_start &&
               it->style.grid_column_start > 0) {
      cSpan = static_cast<size_t>(it->style.grid_column_end - it->style.grid_column_start);
    }
    cSpan = std::min(cSpan, numCols - c0);

    size_t r0 = (it->style.grid_row_start > 0)
                    ? static_cast<size_t>(it->style.grid_row_start - 1)
                    : (cursor / numCols);
    size_t rSpan = 1;
    if (it->style.grid_row_span > 0) {
      rSpan = static_cast<size_t>(it->style.grid_row_span);
    } else if (it->style.grid_row_end > it->style.grid_row_start &&
               it->style.grid_row_start > 0) {
      rSpan = static_cast<size_t>(it->style.grid_row_end - it->style.grid_row_start);
    }
    if (r0 + rSpan > rowHeights.size()) rowHeights.resize(r0 + rSpan, 0.0f);

    // Измеряем элемент в его ячейке
    float cellW = 0.0f;
    for (size_t c = c0; c < c0 + cSpan; ++c) {
      cellW += colWidths[c];
      if (c > c0) cellW += colGap;
    }
    LayoutBlock(*it, cellW, containingH, colX[c0], contentY);
    float itemH = it->marginBox().height;
    if (rSpan == 1) {
      rowHeights[r0] = std::max(rowHeights[r0], itemH);
    } else {
      float curSpanH = 0.0f;
      for (size_t rr = r0; rr < r0 + rSpan; ++rr) {
        curSpanH += rowHeights[rr];
        if (rr > r0) curSpanH += rowGap;
      }
      if (itemH > curSpanH) {
        rowHeights[r0 + rSpan - 1] += (itemH - curSpanH);
      }
    }
    placed.push_back({it, c0, cSpan, r0, rSpan});
    cursor += cSpan;
  }

  // Вычисляем финальные Y-позиции строк и сдвигаем элементы на свои места
  std::vector<float> rowY(rowHeights.size(), contentY);
  for (size_t r = 1; r < rowHeights.size(); ++r) {
    rowY[r] = rowY[r - 1] + rowHeights[r - 1] + rowGap;
  }
  for (const auto& p : placed) {
    float curTop = p.item->marginBox().y;
    ShiftSubtree(*p.item, 0.0f, rowY[p.rowStart] - curTop);
    if (p.rowSpan > 1 && p.item->style.height.is_auto) {
      float spanH = 0.0f;
      for (size_t rr = p.rowStart; rr < p.rowStart + p.rowSpan; ++rr) {
        spanH += rowHeights[rr];
        if (rr > p.rowStart) spanH += rowGap;
      }
      float chromeV = p.item->margin.top + p.item->margin.bottom +
                      p.item->border.top + p.item->border.bottom +
                      p.item->padding.top + p.item->padding.bottom;
      p.item->contentBox.height = std::max(p.item->contentBox.height, spanH - chromeV);
    }
  }

  float totalH = 0.0f;
  for (size_t r = 0; r < rowHeights.size(); ++r) {
    totalH += rowHeights[r];
    if (r + 1 < rowHeights.size()) totalH += rowGap;
  }
  box.contentBox.height =
      !s.height.is_auto
          ? ResolveSpecifiedHeight(box, containingH, mViewportW, mViewportH)
          : totalH;
  (void)containingW;
  (void)originX;
  (void)originY;
}

//-----------------------------------------------------------------------------
// CSS Table Layout (layout/tables/)
//-----------------------------------------------------------------------------

void PresShell::LayoutTable(LayoutBox& box, float containingW,
                            float containingH, float originX, float originY) {
  float contentX = box.contentBox.x;
  float contentY = box.contentBox.y;
  float availW = box.contentBox.width;

  // Собираем строки (включая вложенные в thead/tbody/tfoot)
  std::vector<LayoutBox*> rows;
  auto collectRows = [&](auto& self, LayoutBox& cur) -> void {
    for (auto& ch : cur.children) {
      if (ch->kind == BoxKind::TableRow) {
        rows.push_back(ch.get());
      } else {
        self(self, *ch);
      }
    }
  };
  collectRows(collectRows, box);

  size_t maxCols = 1;
  for (LayoutBox* r : rows) {
    maxCols = std::max(maxCols, r->children.size());
  }
  float cellW = availW / static_cast<float>(maxCols);
  float y = contentY;

  for (LayoutBox* r : rows) {
    r->contentBox.x = contentX;
    r->contentBox.y = y;
    r->contentBox.width = availW;
    float rowH = 0.0f;
    float x = contentX;
    for (auto& cell : r->children) {
      LayoutBlock(*cell, cellW, containingH, x, y);
      rowH = std::max(rowH, cell->marginBox().height);
      x += cellW;
    }
    r->contentBox.height = rowH;
    y += rowH;
  }

  box.contentBox.height = !box.style.height.is_auto
                              ? ResolveSpecifiedHeight(box, containingH, mViewportW, mViewportH)
                              : (y - contentY);
  (void)containingW;
  (void)originX;
  (void)originY;
}

//-----------------------------------------------------------------------------
// Позиционированные элементы (position: absolute / fixed)
//-----------------------------------------------------------------------------

void PresShell::LayoutPositionedChildren(LayoutBox& box, float viewportW,
                                         float viewportH) {
  Rect cb = box.paddingBox();
  for (auto& ch : box.children) {
    ch->containingBlock = cb;
    if (ch->isOutOfFlow()) {
      bool isFixed = (ch->style.position == Position::Fixed);
      Rect ref = isFixed ? Rect{0, 0, viewportW, viewportH} : cb;
      float px = ref.x + ch->style.left.value_or(0.0f);
      float py = ref.y + ch->style.top.value_or(0.0f);
      LayoutBlock(*ch, ref.width, ref.height, px, py);
      if (!ch->style.left.has_value() && ch->style.right.has_value()) {
        float targetX = ref.right() - *ch->style.right - ch->marginBox().width;
        ShiftSubtree(*ch, targetX - ch->marginBox().x, 0.0f);
      }
      if (!ch->style.top.has_value() && ch->style.bottom.has_value()) {
        float targetY = ref.bottom() - *ch->style.bottom - ch->marginBox().height;
        ShiftSubtree(*ch, 0.0f, targetY - ch->marginBox().y);
      }
    }
    LayoutPositionedChildren(*ch, viewportW, viewportH);
  }
}

void PresShell::reflow(dom::Document& doc, float viewportWidth,
                       float viewportHeight) {
  mViewportW = std::max(1.0f, viewportWidth);
  mViewportH = std::max(1.0f, viewportHeight);
  mNextHitTag = 1;
  mElementToBox.clear();
  mTagToElement.clear();

  dom::Element* rootEl = doc.documentElement();
  if (!rootEl) {
    mRoot.reset();
    return;
  }

  std::unordered_map<std::string, int32_t> counters;
  mRoot = BuildFrameTree(*rootEl, rootEl->computedStyle, counters);
  if (!mRoot) return;

  LayoutBlock(*mRoot, mViewportW, mViewportH, 0.0f, 0.0f);
  LayoutPositionedChildren(*mRoot, mViewportW, mViewportH);

  // Индексируем Element* -> LayoutBox* для быстрого поиска
  auto index = [&](auto& self, const LayoutBox& b) -> void {
    if (b.node && b.node->nodeType() == dom::NodeType::Element) {
      mElementToBox[static_cast<const dom::Element*>(b.node)] = &b;
    }
    for (const auto& ch : b.children) self(self, *ch);
  };
  index(index, *mRoot);
}

//-----------------------------------------------------------------------------
// Генерация WebRender DisplayList (с z-index, тенями, градиентами, <canvas>)
//-----------------------------------------------------------------------------

void PresShell::PaintBox(const LayoutBox& box, webrender::DisplayListBuilder& dl,
                         webrender::ResourceStore& resources,
                         webrender::LayoutPoint scrollOffset) const {
  const auto& s = box.style;
  if (s.visibility == style::values::specified::Visibility::Hidden) return;

  // Поддержка CSS position: sticky (зажатие в пределах содержащего блока родителя)
  // и position: fixed (компенсация scrollOffset, привязка к вьюпорту)
  float extraDx = 0.0f;
  float extraDy = 0.0f;
  if (s.position == Position::Fixed) {
    extraDx = scrollOffset.x;
    extraDy = scrollOffset.y;
  } else if (s.position == Position::Sticky) {
    Rect bb0 = box.borderBox();
    if (s.top.has_value()) {
      float desiredY = scrollOffset.y + *s.top;
      if (desiredY > bb0.y) {
        float maxY = box.containingBlock.bottom() > 0.0f
                         ? std::max(bb0.y, box.containingBlock.bottom() - bb0.height)
                         : desiredY;
        extraDy = std::min(desiredY, maxY) - bb0.y;
      }
    }
    if (s.left.has_value()) {
      float desiredX = scrollOffset.x + *s.left;
      if (desiredX > bb0.x) {
        float maxX = box.containingBlock.right() > 0.0f
                         ? std::max(bb0.x, box.containingBlock.right() - bb0.width)
                         : desiredX;
        extraDx = std::min(desiredX, maxX) - bb0.x;
      }
    }
  }

  auto parsedFilters = ParseCssFilterList(s.filter);
  auto parsedBlend = ParseCssBlendMode(s.mix_blend_mode);
  bool needsStacking = (s.opacity < 0.999f) || s.has_transform ||
                       !parsedFilters.empty() ||
                       parsedBlend != webrender::MixBlendMode::Normal ||
                       extraDx != 0.0f || extraDy != 0.0f;
  if (needsStacking) {
    webrender::PushStackingContextItem sc;
    sc.bounds = box.borderBox().toWr();
    sc.opacity = s.opacity;
    sc.blendMode = parsedBlend;
    sc.filters = std::move(parsedFilters);
    if (s.has_transform) sc.transform.m = s.transform;
    sc.transform.m[3] += extraDx;
    sc.transform.m[7] += extraDy;
    sc.hitTag = box.hitTag;
    dl.pushStackingContext(sc);
  }

  Rect bb = box.borderBox();
  webrender::BorderRadius rad{s.border_radius[0], s.border_radius[1],
                              s.border_radius[2], s.border_radius[3]};

  // 0. CSS clip-path (inset() / circle())
  webrender::LayoutRect clipPathRect{};
  webrender::BorderRadius clipPathRad{};
  bool hasClipPath = TryParseClipPath(s.clip_path, bb, clipPathRect, clipPathRad);
  if (hasClipPath) {
    dl.pushClip(clipPathRect, clipPathRad);
  }

  // 1. Внешние тени (box-shadow)
  for (const auto& sh : s.box_shadows) {
    if (!sh.inset) {
      webrender::BoxShadowItem item;
      item.boxBounds = bb.toWr();
      item.offset = {sh.offset_x, sh.offset_y};
      item.color = ToWrColor(sh.color);
      item.blurRadius = sh.blur_radius;
      item.spreadRadius = sh.spread_radius;
      item.borderRadius = rad;
      item.inset = false;
      dl.pushBoxShadow(item);
    }
  }

  // 2. Фон (background-color + background-image linear-gradient)
  if (box.kind != BoxKind::Text) {
    if (s.background_color.alpha > 0.001f) {
      dl.pushRect(bb.toWr(), ToWrColor(s.background_color), rad, box.hitTag);
    } else if (box.hitTag != 0 && !bb.toWr().isEmpty()) {
      // Невидимый хит-таргет для кликабельности прозрачных блоков/кнопок
      dl.pushRect(bb.toWr(), webrender::ColorF::transparent(), rad, box.hitTag);
    }
    if (!s.background_image.empty()) {
      webrender::LinearGradientItem lg;
      webrender::RadialGradientItem rg;
      if (TryParseLinearGradient(s.background_image, bb, lg)) {
        lg.radius = rad;
        dl.pushLinearGradient(lg);
      } else if (TryParseRadialGradient(s.background_image, bb, rg)) {
        rg.borderRadius = rad;
        dl.pushRadialGradient(rg);
      }
    }
  }

  // 3. Внутренние тени (inset box-shadow)
  for (const auto& sh : s.box_shadows) {
    if (sh.inset) {
      webrender::BoxShadowItem item;
      item.boxBounds = bb.toWr();
      item.offset = {sh.offset_x, sh.offset_y};
      item.color = ToWrColor(sh.color);
      item.blurRadius = sh.blur_radius;
      item.spreadRadius = sh.spread_radius;
      item.borderRadius = rad;
      item.inset = true;
      dl.pushBoxShadow(item);
    }
  }

  // 4. Рамки (border)
  if (box.border.top > 0 || box.border.right > 0 || box.border.bottom > 0 ||
      box.border.left > 0) {
    webrender::BorderItem bi;
    bi.bounds = bb.toWr();
    bi.radius = rad;
    auto makeSide = [&](const style::values::computed::BorderSide& bs) {
      auto col = bs.use_current_color ? s.color : bs.color;
      return webrender::BorderSideSpec{bs.width, ToWrBorderStyle(bs.style),
                                       ToWrColor(col)};
    };
    bi.top = makeSide(s.border_top);
    bi.right = makeSide(s.border_right);
    bi.bottom = makeSide(s.border_bottom);
    bi.left = makeSide(s.border_left);
    dl.pushBorder(bi);
  }

  // 5. Содержимое <canvas> и <img> (RGBA8-буфер регистрируется в ResourceStore!)
  if (box.kind == BoxKind::Canvas && box.node) {
    auto* el = static_cast<dom::Element*>(box.node);
    auto* ctx = el->getContext2D();
    if (ctx && !ctx->pixels().empty()) {
      auto key = resources.addImage(ctx->width(), ctx->height(), ctx->pixels());
      dl.pushImage(box.contentBox.toWr(), key, rad, 1.0f, box.hitTag);
    }
  } else if (box.kind == BoxKind::Image && box.node) {
    auto* el = static_cast<dom::Element*>(box.node);
    if (el->decodedImageWidth > 0 && el->decodedImageHeight > 0 &&
        el->decodedImageRgba.size() ==
            static_cast<size_t>(el->decodedImageWidth) *
                static_cast<size_t>(el->decodedImageHeight) * 4) {
      auto key = resources.addImage(el->decodedImageWidth, el->decodedImageHeight,
                                    el->decodedImageRgba);
      dl.pushImage(box.contentBox.toWr(), key, rad, 1.0f, box.hitTag);
    }
  } else if (box.kind == BoxKind::Svg && box.node) {
    auto* el = static_cast<dom::Element*>(box.node);
    int rw = std::max(1, static_cast<int>(std::lround(box.contentBox.width)));
    int rh = std::max(1, static_cast<int>(std::lround(box.contentBox.height)));
    auto rast = svg::RenderSvgElement(*el, rw, rh);
    if (rast.valid()) {
      auto key = resources.addImage(rast.width, rast.height, rast.rgba);
      dl.pushImage(box.contentBox.toWr(), key, rad, 1.0f, box.hitTag);
    }
  } else if (box.kind == BoxKind::HorizontalRule) {
    webrender::ColorF lineCol = s.color.alpha > 0.01f
                                    ? ToWrColor(s.color)
                                    : webrender::ColorF::fromU8(160, 160, 170);
    dl.pushRect(box.contentBox.toWr(), lineCol, {}, box.hitTag);
  } else if (box.kind == BoxKind::FormControl && box.node) {
    auto* el = static_cast<dom::Element*>(box.node);
    std::string type = el->getAttribute("type");
    for (auto& c : type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (type != "hidden" && !bb.toWr().isEmpty()) {
      bool isRadio = (type == "radio");
      bool isCheck = (type == "checkbox");
      webrender::BorderRadius ctrlRad =
          isRadio ? webrender::BorderRadius::uniform(bb.height * 0.5f)
                  : webrender::BorderRadius::uniform(4.0f);
      webrender::ColorF bg = s.background_color.alpha > 0.01f
                                 ? ToWrColor(s.background_color)
                                 : webrender::ColorF::fromU8(255, 255, 255);
      dl.pushRect(bb.toWr(), bg, ctrlRad, box.hitTag);
      webrender::BorderItem bi;
      bi.bounds = bb.toWr();
      bi.radius = ctrlRad;
      webrender::BorderSideSpec side{1.0f, webrender::BorderStyle::Solid,
                                     webrender::ColorF::fromU8(120, 120, 132)};
      bi.top = bi.right = bi.bottom = bi.left = side;
      dl.pushBorder(bi);

      if (isCheck || isRadio) {
        if (el->checked || el->hasAttribute("checked")) {
          webrender::LayoutRect inner{bb.x + 3.0f, bb.y + 3.0f,
                                      std::max(2.0f, bb.width - 6.0f),
                                      std::max(2.0f, bb.height - 6.0f)};
          dl.pushRect(inner, webrender::ColorF::fromU8(0, 96, 223),
                      isRadio ? webrender::BorderRadius::uniform(inner.height * 0.5f)
                              : webrender::BorderRadius::uniform(2.0f),
                      box.hitTag);
        }
      } else {
        std::string txt = !el->inputValue.empty() ? el->inputValue
                                                  : el->getAttribute("value");
        bool isPlaceholder = false;
        if (txt.empty()) {
          txt = el->getAttribute("placeholder");
          isPlaceholder = true;
        }
        if (!txt.empty()) {
          webrender::ColorF tcol =
              isPlaceholder ? webrender::ColorF::fromU8(140, 140, 150)
                            : ToWrColor(s.color);
          dl.pushText({bb.x + 6.0f, bb.y + 5.0f}, txt,
                      std::min(s.font_size, 14.0f), tcol, 400.0f, false, false,
                      box.hitTag);
        }
      }
    }
  }

  // 6. Маркер списка (<li>) и текстовые строки
  if (!box.listMarker.empty()) {
    float markerX = std::max(0.0f, box.contentBox.x - std::max(16.0f, s.font_size * 1.1f));
    dl.pushText({markerX, box.contentBox.y}, box.listMarker, s.font_size,
                ToWrColor(s.color), s.font_weight, false, false, box.hitTag);
  }
  if (box.kind == BoxKind::Text) {
    for (const auto& ln : box.lines) {
      dl.pushText({ln.x, ln.y}, ln.text, s.font_size, ToWrColor(s.color),
                  s.font_weight, s.text_decoration_underline,
                  s.text_decoration_line_through, box.hitTag);
    }
  }

  // 7. Клиппинг при overflow: hidden / scroll / auto
  bool clipOverflow =
      (s.overflow_x != style::values::specified::Overflow::Visible ||
       s.overflow_y != style::values::specified::Overflow::Visible);
  if (clipOverflow) {
    dl.pushClip(box.paddingBox().toWr(), rad);
  }

  // 8. Дочерние фреймы, отсортированные по z-index (стабильный порядок DOM)
  std::vector<const LayoutBox*> ordered;
  ordered.reserve(box.children.size());
  for (const auto& ch : box.children) ordered.push_back(ch.get());
  std::stable_sort(ordered.begin(), ordered.end(),
                   [](const LayoutBox* a, const LayoutBox* b) {
                     int za = a->style.z_index.value_or(0);
                     int zb = b->style.z_index.value_or(0);
                     return za < zb;
                   });
  for (const LayoutBox* ch : ordered) {
    PaintBox(*ch, dl, resources, scrollOffset);
  }

  if (clipOverflow) dl.popClip();
  if (hasClipPath) dl.popClip();
  if (needsStacking) dl.popStackingContext();
}

webrender::BuiltDisplayList PresShell::buildDisplayList(
    webrender::ResourceStore& resources, webrender::LayoutPoint scrollOffset,
    uint64_t epoch) const {
  webrender::DisplayListBuilder dl({0, 1}, {mViewportW, contentHeight()});
  if (!mRoot) return dl.finalize(epoch);

  bool hasScroll = (scrollOffset.x != 0.0f || scrollOffset.y != 0.0f);
  if (hasScroll) {
    webrender::PushStackingContextItem sc;
    sc.bounds = {0, 0, mViewportW, mViewportH};
    sc.scrollOffset = scrollOffset;
    dl.pushStackingContext(sc);
  }

  PaintBox(*mRoot, dl, resources, scrollOffset);

  if (hasScroll) dl.popStackingContext();
  return dl.finalize(epoch);
}

const LayoutBox* PresShell::findBoxForElement(
    const dom::Element* el) const noexcept {
  auto it = mElementToBox.find(el);
  return it != mElementToBox.end() ? it->second : nullptr;
}

dom::Element* PresShell::elementForHitTag(uint64_t tag) const noexcept {
  auto it = mTagToElement.find(tag);
  return it != mTagToElement.end() ? it->second : nullptr;
}

dom::Element* PresShell::hitTest(float x, float y,
                                 webrender::LayoutPoint scrollOffset) const {
  if (!mRoot) return nullptr;
  webrender::ResourceStore dummyRes;
  auto dl = buildDisplayList(dummyRes, scrollOffset, 1);
  webrender::Renderer r;
  auto hits = r.hitTest(dl, {x, y});
  for (const auto& h : hits.items) {
    if (auto* el = elementForHitTag(h.tag)) return el;
  }
  return nullptr;
}

}  // namespace layout

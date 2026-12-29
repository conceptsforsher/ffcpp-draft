/* MPL 2.0 - layout/svg_renderer
 *
 * Реализация парсера и антиалиасингового растеризатора SVG 1.1/2.0.
 */
#include "layout/svg_renderer.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

#include "dom/html_parser.hpp"
#include "webrender/swgl.hpp"

namespace layout::svg {

namespace {

constexpr float kPi = 3.14159265358979323846f;

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char ch : s) out.push_back(static_cast<char>(std::tolower(ch)));
  return out;
}

std::string TrimAscii(std::string_view s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return std::string(s.substr(a, b - a));
}

std::vector<float> ParseNumberList(std::string_view s) {
  std::vector<float> nums;
  size_t i = 0;
  const size_t n = s.size();
  while (i < n) {
    while (i < n && (std::isspace(static_cast<unsigned char>(s[i])) || s[i] == ',')) {
      ++i;
    }
    if (i >= n) break;
    const char* start = s.data() + i;
    char* end = nullptr;
    // Создаём нуль-терминированный срез ограниченной длины для безопасного strtof
    std::string tmp(s.substr(i, std::min<size_t>(48, n - i)));
    float v = std::strtof(tmp.c_str(), &end);
    size_t consumed = static_cast<size_t>(end - tmp.c_str());
    if (consumed == 0) {
      ++i;
      continue;
    }
    (void)start;
    nums.push_back(v);
    i += consumed;
  }
  return nums;
}

float ParseLengthAttr(std::string_view raw, float fallback = 0.0f) {
  std::string s = TrimAscii(raw);
  if (s.empty()) return fallback;
  char* end = nullptr;
  float v = std::strtof(s.c_str(), &end);
  if (end == s.c_str() || !std::isfinite(v)) return fallback;
  return v;
}

struct RgbaColor {
  uint8_t r{0}, g{0}, b{0}, a{255};
  bool isNone{false};
};

int HexNib(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

bool ParseSvgColor(std::string_view raw, RgbaColor currentColor, RgbaColor& out) {
  std::string s = ToLowerAscii(TrimAscii(raw));
  if (s.empty()) return false;
  if (s == "none" || s == "transparent") {
    out = {0, 0, 0, 0, s == "none"};
    return true;
  }
  if (s == "currentcolor") {
    out = currentColor;
    out.isNone = false;
    return true;
  }
  if (s[0] == '#') {
    if (s.size() == 4) {
      int r = HexNib(s[1]), g = HexNib(s[2]), b = HexNib(s[3]);
      if (r >= 0 && g >= 0 && b >= 0) {
        out = {static_cast<uint8_t>(r * 17), static_cast<uint8_t>(g * 17),
               static_cast<uint8_t>(b * 17), 255, false};
        return true;
      }
    } else if (s.size() == 7 || s.size() == 9) {
      int r1 = HexNib(s[1]), r2 = HexNib(s[2]);
      int g1 = HexNib(s[3]), g2 = HexNib(s[4]);
      int b1 = HexNib(s[5]), b2 = HexNib(s[6]);
      if (r1 >= 0 && r2 >= 0 && g1 >= 0 && g2 >= 0 && b1 >= 0 && b2 >= 0) {
        uint8_t a = 255;
        if (s.size() == 9) {
          int a1 = HexNib(s[7]), a2 = HexNib(s[8]);
          if (a1 >= 0 && a2 >= 0) a = static_cast<uint8_t>((a1 << 4) | a2);
        }
        out = {static_cast<uint8_t>((r1 << 4) | r2),
               static_cast<uint8_t>((g1 << 4) | g2),
               static_cast<uint8_t>((b1 << 4) | b2), a, false};
        return true;
      }
    }
    return false;
  }
  if (s.rfind("rgb(", 0) == 0 || s.rfind("rgba(", 0) == 0) {
    auto lp = s.find('(');
    auto rp = s.rfind(')');
    if (lp != std::string::npos && rp != std::string::npos && rp > lp) {
      auto nums = ParseNumberList(s.substr(lp + 1, rp - lp - 1));
      if (nums.size() >= 3) {
        auto clampU8 = [](float v) -> uint8_t {
          return static_cast<uint8_t>(std::clamp(std::lround(v), 0L, 255L));
        };
        uint8_t a = 255;
        if (nums.size() >= 4) {
          float af = nums[3] <= 1.0f ? nums[3] * 255.0f : nums[3];
          a = clampU8(af);
        }
        out = {clampU8(nums[0]), clampU8(nums[1]), clampU8(nums[2]), a, false};
        return true;
      }
    }
    return false;
  }

  static const std::unordered_map<std::string, RgbaColor> kNamed = {
      {"black", {0, 0, 0, 255, false}},
      {"white", {255, 255, 255, 255, false}},
      {"red", {255, 0, 0, 255, false}},
      {"green", {0, 128, 0, 255, false}},
      {"lime", {0, 255, 0, 255, false}},
      {"blue", {0, 0, 255, 255, false}},
      {"yellow", {255, 255, 0, 255, false}},
      {"cyan", {0, 255, 255, 255, false}},
      {"aqua", {0, 255, 255, 255, false}},
      {"magenta", {255, 0, 255, 255, false}},
      {"fuchsia", {255, 0, 255, 255, false}},
      {"orange", {255, 165, 0, 255, false}},
      {"purple", {128, 0, 128, 255, false}},
      {"navy", {0, 0, 128, 255, false}},
      {"teal", {0, 128, 128, 255, false}},
      {"gray", {128, 128, 128, 255, false}},
      {"grey", {128, 128, 128, 255, false}},
      {"silver", {192, 192, 192, 255, false}},
      {"maroon", {128, 0, 0, 255, false}},
      {"olive", {128, 128, 0, 255, false}},
      {"pink", {255, 192, 203, 255, false}},
      {"gold", {255, 215, 0, 255, false}},
      {"coral", {255, 127, 80, 255, false}},
      {"crimson", {220, 20, 60, 255, false}},
      {"indigo", {75, 0, 130, 255, false}},
      {"steelblue", {70, 130, 180, 255, false}},
  };
  if (auto it = kNamed.find(s); it != kNamed.end()) {
    out = it->second;
    return true;
  }
  return false;
}

// Извлечение свойства из inline style="..." или атрибута элемента.
std::string GetSvgStyleOrAttr(const dom::Element& el, std::string_view propName) {
  std::string inlineStyle = el.getAttribute("style");
  if (!inlineStyle.empty()) {
    std::string target = ToLowerAscii(propName);
    size_t pos = 0;
    while (pos < inlineStyle.size()) {
      size_t semi = inlineStyle.find(';', pos);
      std::string_view decl = (semi == std::string::npos)
                                  ? std::string_view(inlineStyle).substr(pos)
                                  : std::string_view(inlineStyle).substr(pos, semi - pos);
      size_t colon = decl.find(':');
      if (colon != std::string_view::npos) {
        if (ToLowerAscii(TrimAscii(decl.substr(0, colon))) == target) {
          return TrimAscii(decl.substr(colon + 1));
        }
      }
      if (semi == std::string::npos) break;
      pos = semi + 1;
    }
  }
  return el.getAttribute(propName);
}

struct SvgPaintState {
  SvgTransform transform{SvgTransform::identity()};
  RgbaColor fill{0, 0, 0, 255, false};  // По умолчанию в SVG fill = black
  RgbaColor stroke{0, 0, 0, 0, true};   // По умолчанию stroke = none
  RgbaColor currentColor{0, 0, 0, 255, false};
  float strokeWidth{1.0f};
  float opacity{1.0f};
  float fillOpacity{1.0f};
  float strokeOpacity{1.0f};
  float fontSize{16.0f};
  bool evenOdd{false};
};

// Смешивание пикселя (source-over в straight alpha RGBA8)
void BlendPixel(webrender::swgl::Framebuffer& fb, int x, int y,
                uint8_t sr, uint8_t sg, uint8_t sb, float sa) noexcept {
  if (x < 0 || y < 0 || x >= fb.width() || y >= fb.height() || sa <= 0.001f) return;
  uint8_t* dst = fb.data() + (static_cast<size_t>(y) * static_cast<size_t>(fb.width()) +
                              static_cast<size_t>(x)) * 4;
  float a = std::clamp(sa, 0.0f, 1.0f);
  float da = static_cast<float>(dst[3]) / 255.0f;
  float outA = a + da * (1.0f - a);
  if (outA <= 1e-5f) return;
  auto mixCh = [&](uint8_t sc, uint8_t dc) -> uint8_t {
    float v = (static_cast<float>(sc) * a + static_cast<float>(dc) * da * (1.0f - a)) / outA;
    return static_cast<uint8_t>(std::clamp(std::lround(v), 0L, 255L));
  };
  dst[0] = mixCh(sr, dst[0]);
  dst[1] = mixCh(sg, dst[1]);
  dst[2] = mixCh(sb, dst[2]);
  dst[3] = static_cast<uint8_t>(std::clamp(std::lround(outA * 255.0f), 0L, 255L));
}

// Сканлайн-растеризация набора замкнутых полигонов с 2x2 суперсэмплингом (nonzero / evenodd)
void RasterizeFill(webrender::swgl::Framebuffer& fb,
                   const std::vector<SvgSubpath>& paths,
                   RgbaColor color, float alphaScale, bool evenOdd) {
  if (color.isNone || color.a == 0 || alphaScale <= 0.001f || paths.empty()) return;
  float baseAlpha = (static_cast<float>(color.a) / 255.0f) * alphaScale;

  struct Edge {
    float x0, y0, x1, y1;
    int dir;
  };
  std::vector<Edge> edges;
  float minY = 1e9f, maxY = -1e9f;
  for (const auto& sp : paths) {
    if (sp.points.size() < 2) continue;
    size_t count = sp.points.size();
    for (size_t i = 0; i < count; ++i) {
      SvgPoint p0 = sp.points[i];
      SvgPoint p1 = sp.points[(i + 1) % count];
      if (!sp.closed && i + 1 == count) {
        // В SVG даже незамкнутый path при fill неявно замыкается от последней к первой точке
        p1 = sp.points[0];
      }
      if (std::fabs(p0.y - p1.y) < 1e-5f) continue;
      if (p0.y < p1.y) {
        edges.push_back({p0.x, p0.y, p1.x, p1.y, 1});
        minY = std::min(minY, p0.y);
        maxY = std::max(maxY, p1.y);
      } else {
        edges.push_back({p1.x, p1.y, p0.x, p0.y, -1});
        minY = std::min(minY, p1.y);
        maxY = std::max(maxY, p0.y);
      }
    }
  }
  if (edges.empty()) return;

  int yStart = std::max(0, static_cast<int>(std::floor(minY)));
  int yEnd = std::min(fb.height() - 1, static_cast<int>(std::ceil(maxY)));
  if (yStart > yEnd) return;

  const int w = fb.width();
  std::vector<float> rowCov(static_cast<size_t>(w), 0.0f);
  std::vector<std::pair<float, int>> crossings;
  constexpr int kSubY = 2;
  constexpr float kSubOffsets[kSubY] = {0.25f, 0.75f};

  for (int y = yStart; y <= yEnd; ++y) {
    std::fill(rowCov.begin(), rowCov.end(), 0.0f);
    bool rowTouched = false;
    for (int sy = 0; sy < kSubY; ++sy) {
      float scanY = static_cast<float>(y) + kSubOffsets[sy];
      crossings.clear();
      for (const auto& e : edges) {
        if (scanY >= e.y0 && scanY < e.y1) {
          float t = (scanY - e.y0) / (e.y1 - e.y0);
          float x = e.x0 + t * (e.x1 - e.x0);
          crossings.emplace_back(x, e.dir);
        }
      }
      if (crossings.empty()) continue;
      std::sort(crossings.begin(), crossings.end(),
                [](const auto& a, const auto& b) { return a.first < b.first; });

      int winding = 0;
      for (size_t i = 0; i + 1 < crossings.size(); ++i) {
        winding += crossings[i].second;
        bool inside = evenOdd ? ((winding & 1) != 0) : (winding != 0);
        if (!inside) continue;
        float xL = std::max(0.0f, crossings[i].first);
        float xR = std::min(static_cast<float>(w), crossings[i + 1].first);
        if (xR <= xL) continue;
        int ix0 = std::max(0, static_cast<int>(std::floor(xL)));
        int ix1 = std::min(w - 1, static_cast<int>(std::ceil(xR)) - 1);
        for (int x = ix0; x <= ix1; ++x) {
          float covX = std::min(xR, static_cast<float>(x + 1)) -
                       std::max(xL, static_cast<float>(x));
          if (covX > 0.0f) {
            rowCov[static_cast<size_t>(x)] += covX * (1.0f / static_cast<float>(kSubY));
            rowTouched = true;
          }
        }
      }
    }
    if (!rowTouched) continue;
    for (int x = 0; x < w; ++x) {
      float cov = rowCov[static_cast<size_t>(x)];
      if (cov > 0.001f) {
        BlendPixel(fb, x, y, color.r, color.g, color.b, baseAlpha * cov);
      }
    }
  }
}

// Растеризация обводки (stroke) — капсула вокруг каждого отрезка полилинии
void RasterizeStrokeSegment(webrender::swgl::Framebuffer& fb, SvgPoint a,
                            SvgPoint b, float halfW, RgbaColor color,
                            float baseAlpha) {
  float minX = std::min(a.x, b.x) - halfW - 1.0f;
  float maxX = std::max(a.x, b.x) + halfW + 1.0f;
  float minY = std::min(a.y, b.y) - halfW - 1.0f;
  float maxY = std::max(a.y, b.y) + halfW + 1.0f;
  int x0 = std::max(0, static_cast<int>(std::floor(minX)));
  int x1 = std::min(fb.width() - 1, static_cast<int>(std::ceil(maxX)));
  int y0 = std::max(0, static_cast<int>(std::floor(minY)));
  int y1 = std::min(fb.height() - 1, static_cast<int>(std::ceil(maxY)));
  if (x0 > x1 || y0 > y1) return;

  float dx = b.x - a.x;
  float dy = b.y - a.y;
  float len2 = dx * dx + dy * dy;

  for (int y = y0; y <= y1; ++y) {
    float py = static_cast<float>(y) + 0.5f;
    for (int x = x0; x <= x1; ++x) {
      float px = static_cast<float>(x) + 0.5f;
      float t = (len2 > 1e-6f) ? std::clamp(((px - a.x) * dx + (py - a.y) * dy) / len2, 0.0f, 1.0f) : 0.0f;
      float cx = a.x + t * dx;
      float cy = a.y + t * dy;
      float dist = std::hypot(px - cx, py - cy);
      float cov = std::clamp(halfW + 0.5f - dist, 0.0f, 1.0f);
      if (cov > 0.001f) {
        BlendPixel(fb, x, y, color.r, color.g, color.b, baseAlpha * cov);
      }
    }
  }
}

void RasterizeStroke(webrender::swgl::Framebuffer& fb,
                     const std::vector<SvgSubpath>& paths,
                     RgbaColor color, float strokeWidth, float alphaScale) {
  if (color.isNone || color.a == 0 || strokeWidth <= 0.0f || alphaScale <= 0.001f) {
    return;
  }
  float baseAlpha = (static_cast<float>(color.a) / 255.0f) * alphaScale;
  float halfW = std::max(0.5f, strokeWidth * 0.5f);
  for (const auto& sp : paths) {
    if (sp.points.size() < 2) continue;
    for (size_t i = 0; i + 1 < sp.points.size(); ++i) {
      RasterizeStrokeSegment(fb, sp.points[i], sp.points[i + 1], halfW, color, baseAlpha);
    }
    if (sp.closed && sp.points.size() >= 2) {
      RasterizeStrokeSegment(fb, sp.points.back(), sp.points.front(), halfW, color, baseAlpha);
    }
  }
}

void AppendCubicBezier(std::vector<SvgPoint>& pts, SvgPoint p0, SvgPoint p1,
                       SvgPoint p2, SvgPoint p3, int steps = 16) {
  for (int i = 1; i <= steps; ++i) {
    float t = static_cast<float>(i) / static_cast<float>(steps);
    float mt = 1.0f - t;
    float x = mt * mt * mt * p0.x + 3.0f * mt * mt * t * p1.x +
              3.0f * mt * t * t * p2.x + t * t * t * p3.x;
    float y = mt * mt * mt * p0.y + 3.0f * mt * mt * t * p1.y +
              3.0f * mt * t * t * p2.y + t * t * t * p3.y;
    pts.push_back({x, y});
  }
}

void AppendQuadBezier(std::vector<SvgPoint>& pts, SvgPoint p0, SvgPoint p1,
                      SvgPoint p2, int steps = 12) {
  for (int i = 1; i <= steps; ++i) {
    float t = static_cast<float>(i) / static_cast<float>(steps);
    float mt = 1.0f - t;
    float x = mt * mt * p0.x + 2.0f * mt * t * p1.x + t * t * p2.x;
    float y = mt * mt * p0.y + 2.0f * mt * t * p1.y + t * t * p2.y;
    pts.push_back({x, y});
  }
}

// Параметризация эллиптической дуги SVG A/a по W3C SVG 1.1 Appendix F.6.5
void AppendSvgArc(std::vector<SvgPoint>& pts, SvgPoint p0, float rx, float ry,
                  float xAxisRotDeg, bool largeArc, bool sweep, SvgPoint p1) {
  if (std::fabs(p0.x - p1.x) < 1e-5f && std::fabs(p0.y - p1.y) < 1e-5f) return;
  rx = std::fabs(rx);
  ry = std::fabs(ry);
  if (rx < 1e-5f || ry < 1e-5f) {
    pts.push_back(p1);
    return;
  }
  float phi = xAxisRotDeg * (kPi / 180.0f);
  float cosPhi = std::cos(phi);
  float sinPhi = std::sin(phi);

  float dx2 = (p0.x - p1.x) * 0.5f;
  float dy2 = (p0.y - p1.y) * 0.5f;
  float x1p = cosPhi * dx2 + sinPhi * dy2;
  float y1p = -sinPhi * dx2 + cosPhi * dy2;

  float lambda = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
  if (lambda > 1.0f) {
    float s = std::sqrt(lambda);
    rx *= s;
    ry *= s;
  }
  float rx2 = rx * rx, ry2 = ry * ry;
  float x1p2 = x1p * x1p, y1p2 = y1p * y1p;
  float num = std::max(0.0f, rx2 * ry2 - rx2 * y1p2 - ry2 * x1p2);
  float den = rx2 * y1p2 + ry2 * x1p2;
  float coef = (den > 1e-9f) ? std::sqrt(num / den) : 0.0f;
  if (largeArc == sweep) coef = -coef;

  float cxp = coef * (rx * y1p / ry);
  float cyp = coef * (-ry * x1p / rx);
  float cx = cosPhi * cxp - sinPhi * cyp + (p0.x + p1.x) * 0.5f;
  float cy = sinPhi * cxp + cosPhi * cyp + (p0.y + p1.y) * 0.5f;

  auto vecAngle = [](float ux, float uy, float vx, float vy) -> float {
    float dot = ux * vx + uy * vy;
    float len = std::hypot(ux, uy) * std::hypot(vx, vy);
    float c = (len > 1e-9f) ? std::clamp(dot / len, -1.0f, 1.0f) : 1.0f;
    float ang = std::acos(c);
    return (ux * vy - uy * vx < 0.0f) ? -ang : ang;
  };

  float ux = (x1p - cxp) / rx;
  float uy = (y1p - cyp) / ry;
  float vx = (-x1p - cxp) / rx;
  float vy = (-y1p - cyp) / ry;
  float theta1 = vecAngle(1.0f, 0.0f, ux, uy);
  float dTheta = vecAngle(ux, uy, vx, vy);
  if (!sweep && dTheta > 0.0f) dTheta -= 2.0f * kPi;
  else if (sweep && dTheta < 0.0f) dTheta += 2.0f * kPi;

  int steps = std::max(8, static_cast<int>(std::ceil(std::fabs(dTheta) / (kPi / 12.0f))));
  for (int i = 1; i <= steps; ++i) {
    float ang = theta1 + dTheta * (static_cast<float>(i) / static_cast<float>(steps));
    float ex = rx * std::cos(ang);
    float ey = ry * std::sin(ang);
    pts.push_back({cosPhi * ex - sinPhi * ey + cx, sinPhi * ex + cosPhi * ey + cy});
  }
}

std::vector<SvgSubpath> TransformPaths(const std::vector<SvgSubpath>& src,
                                       const SvgTransform& t) {
  std::vector<SvgSubpath> out;
  out.reserve(src.size());
  for (const auto& sp : src) {
    SvgSubpath dst;
    dst.closed = sp.closed;
    dst.points.reserve(sp.points.size());
    for (const auto& p : sp.points) dst.points.push_back(t.apply(p));
    out.push_back(std::move(dst));
  }
  return out;
}

void RenderSvgNodeRec(const dom::Node& node, const SvgPaintState& inherited,
                      webrender::swgl::Framebuffer& fb) {
  if (node.nodeType() != dom::NodeType::Element) return;
  const auto& el = static_cast<const dom::Element&>(node);
  std::string tag = ToLowerAscii(el.localName());
  if (tag == "defs" || tag == "title" || tag == "desc" || tag == "metadata" ||
      tag == "style" || tag == "script") {
    return;
  }
  if (ToLowerAscii(GetSvgStyleOrAttr(el, "display")) == "none" ||
      ToLowerAscii(GetSvgStyleOrAttr(el, "visibility")) == "hidden") {
    return;
  }

  SvgPaintState st = inherited;
  if (std::string c = GetSvgStyleOrAttr(el, "color"); !c.empty()) {
    RgbaColor cc;
    if (ParseSvgColor(c, st.currentColor, cc) && !cc.isNone) st.currentColor = cc;
  }
  if (std::string f = GetSvgStyleOrAttr(el, "fill"); !f.empty()) {
    RgbaColor fc;
    if (ParseSvgColor(f, st.currentColor, fc)) st.fill = fc;
  }
  if (std::string sk = GetSvgStyleOrAttr(el, "stroke"); !sk.empty()) {
    RgbaColor sc;
    if (ParseSvgColor(sk, st.currentColor, sc)) st.stroke = sc;
  }
  if (std::string sw = GetSvgStyleOrAttr(el, "stroke-width"); !sw.empty()) {
    st.strokeWidth = std::max(0.0f, ParseLengthAttr(sw, st.strokeWidth));
  }
  if (std::string op = GetSvgStyleOrAttr(el, "opacity"); !op.empty()) {
    st.opacity *= std::clamp(ParseLengthAttr(op, 1.0f), 0.0f, 1.0f);
  }
  if (std::string fop = GetSvgStyleOrAttr(el, "fill-opacity"); !fop.empty()) {
    st.fillOpacity = std::clamp(ParseLengthAttr(fop, 1.0f), 0.0f, 1.0f);
  }
  if (std::string sop = GetSvgStyleOrAttr(el, "stroke-opacity"); !sop.empty()) {
    st.strokeOpacity = std::clamp(ParseLengthAttr(sop, 1.0f), 0.0f, 1.0f);
  }
  if (std::string fr = ToLowerAscii(GetSvgStyleOrAttr(el, "fill-rule")); !fr.empty()) {
    st.evenOdd = (fr == "evenodd");
  }
  if (std::string fs = GetSvgStyleOrAttr(el, "font-size"); !fs.empty()) {
    st.fontSize = std::max(4.0f, ParseLengthAttr(fs, st.fontSize));
  }
  if (std::string tr = el.getAttribute("transform"); !tr.empty()) {
    st.transform = SvgTransform::multiply(st.transform, ParseSvgTransform(tr));
  }

  std::vector<SvgSubpath> localPaths;

  if (tag == "g" || tag == "svg") {
    for (const auto& ch : el.childNodes()) {
      RenderSvgNodeRec(*ch, st, fb);
    }
    return;
  } else if (tag == "rect") {
    float x = ParseLengthAttr(el.getAttribute("x"), 0.0f);
    float y = ParseLengthAttr(el.getAttribute("y"), 0.0f);
    float w = ParseLengthAttr(el.getAttribute("width"), 0.0f);
    float h = ParseLengthAttr(el.getAttribute("height"), 0.0f);
    if (w > 0.0f && h > 0.0f) {
      float rx = ParseLengthAttr(el.getAttribute("rx"), 0.0f);
      float ry = ParseLengthAttr(el.getAttribute("ry"), rx);
      if (rx == 0.0f && ry > 0.0f) rx = ry;
      rx = std::clamp(rx, 0.0f, w * 0.5f);
      ry = std::clamp(ry, 0.0f, h * 0.5f);
      SvgSubpath sp;
      sp.closed = true;
      if (rx <= 0.1f && ry <= 0.1f) {
        sp.points = {{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}};
      } else {
        // Скруглённый прямоугольник с 4 четверть-эллипсами
        auto addCorner = [&](float cx, float cy, float a0, float a1) {
          for (int k = 0; k <= 6; ++k) {
            float a = a0 + (a1 - a0) * (static_cast<float>(k) / 6.0f);
            sp.points.push_back({cx + rx * std::cos(a), cy + ry * std::sin(a)});
          }
        };
        addCorner(x + w - rx, y + ry, -kPi * 0.5f, 0.0f);
        addCorner(x + w - rx, y + h - ry, 0.0f, kPi * 0.5f);
        addCorner(x + rx, y + h - ry, kPi * 0.5f, kPi);
        addCorner(x + rx, y + ry, kPi, kPi * 1.5f);
      }
      localPaths.push_back(std::move(sp));
    }
  } else if (tag == "circle") {
    float cx = ParseLengthAttr(el.getAttribute("cx"), 0.0f);
    float cy = ParseLengthAttr(el.getAttribute("cy"), 0.0f);
    float r = ParseLengthAttr(el.getAttribute("r"), 0.0f);
    if (r > 0.0f) {
      SvgSubpath sp;
      sp.closed = true;
      constexpr int kSegs = 64;
      sp.points.reserve(kSegs);
      for (int i = 0; i < kSegs; ++i) {
        float ang = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(kSegs);
        sp.points.push_back({cx + r * std::cos(ang), cy + r * std::sin(ang)});
      }
      localPaths.push_back(std::move(sp));
    }
  } else if (tag == "ellipse") {
    float cx = ParseLengthAttr(el.getAttribute("cx"), 0.0f);
    float cy = ParseLengthAttr(el.getAttribute("cy"), 0.0f);
    float rx = ParseLengthAttr(el.getAttribute("rx"), 0.0f);
    float ry = ParseLengthAttr(el.getAttribute("ry"), 0.0f);
    if (rx > 0.0f && ry > 0.0f) {
      SvgSubpath sp;
      sp.closed = true;
      constexpr int kSegs = 64;
      sp.points.reserve(kSegs);
      for (int i = 0; i < kSegs; ++i) {
        float ang = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(kSegs);
        sp.points.push_back({cx + rx * std::cos(ang), cy + ry * std::sin(ang)});
      }
      localPaths.push_back(std::move(sp));
    }
  } else if (tag == "line") {
    float x1 = ParseLengthAttr(el.getAttribute("x1"), 0.0f);
    float y1 = ParseLengthAttr(el.getAttribute("y1"), 0.0f);
    float x2 = ParseLengthAttr(el.getAttribute("x2"), 0.0f);
    float y2 = ParseLengthAttr(el.getAttribute("y2"), 0.0f);
    SvgSubpath sp;
    sp.closed = false;
    sp.points = {{x1, y1}, {x2, y2}};
    localPaths.push_back(std::move(sp));
  } else if (tag == "polyline" || tag == "polygon") {
    auto nums = ParseNumberList(el.getAttribute("points"));
    if (nums.size() >= 4) {
      SvgSubpath sp;
      sp.closed = (tag == "polygon");
      for (size_t i = 0; i + 1 < nums.size(); i += 2) {
        sp.points.push_back({nums[i], nums[i + 1]});
      }
      localPaths.push_back(std::move(sp));
    }
  } else if (tag == "path") {
    localPaths = FlattenSvgPath(el.getAttribute("d"));
  } else if (tag == "text") {
    float tx = ParseLengthAttr(el.getAttribute("x"), 0.0f);
    float ty = ParseLengthAttr(el.getAttribute("y"), st.fontSize);
    std::string txt = el.textContent();
    if (!txt.empty() && !st.fill.isNone) {
      SvgPoint pos = st.transform.apply({tx, ty - st.fontSize});
      float sc = st.transform.averageScale();
      webrender::ColorF col{
          static_cast<float>(st.fill.r) / 255.0f,
          static_cast<float>(st.fill.g) / 255.0f,
          static_cast<float>(st.fill.b) / 255.0f,
          (static_cast<float>(st.fill.a) / 255.0f) * st.opacity * st.fillOpacity};
      webrender::TextItem ti;
      float effSize = std::max(6.0f, st.fontSize * sc);
      auto msz = webrender::swgl::MeasureText(txt, effSize, 400.0f);
      ti.origin = {pos.x, pos.y};
      ti.bounds = {pos.x, pos.y, msz.width, msz.height};
      ti.text = std::move(txt);
      ti.fontSize = effSize;
      ti.fontWeight = 400.0f;
      ti.color = col;
      webrender::swgl::DrawText(fb, ti, {});
    }
    return;
  }

  if (localPaths.empty()) return;
  auto worldPaths = TransformPaths(localPaths, st.transform);

  if (tag != "line" && !st.fill.isNone) {
    RasterizeFill(fb, worldPaths, st.fill, st.opacity * st.fillOpacity, st.evenOdd);
  }
  if (!st.stroke.isNone && st.strokeWidth > 0.0f) {
    float effStrokeW = st.strokeWidth * st.transform.averageScale();
    RasterizeStroke(fb, worldPaths, st.stroke, effStrokeW,
                    st.opacity * st.strokeOpacity);
  }
}

}  // namespace

SvgTransform SvgTransform::rotate(float deg, float cx, float cy) noexcept {
  float rad = deg * (kPi / 180.0f);
  float cs = std::cos(rad);
  float sn = std::sin(rad);
  SvgTransform rot{cs, sn, -sn, cs, 0.0f, 0.0f};
  if (cx == 0.0f && cy == 0.0f) return rot;
  return multiply(translate(cx, cy), multiply(rot, translate(-cx, -cy)));
}

SvgTransform SvgTransform::multiply(const SvgTransform& l,
                                    const SvgTransform& r) noexcept {
  return {
      l.a * r.a + l.c * r.b,
      l.b * r.a + l.d * r.b,
      l.a * r.c + l.c * r.d,
      l.b * r.c + l.d * r.d,
      l.a * r.e + l.c * r.f + l.e,
      l.b * r.e + l.d * r.f + l.f,
  };
}

float SvgTransform::averageScale() const noexcept {
  float sx = std::hypot(a, b);
  float sy = std::hypot(c, d);
  return std::max(0.01f, (sx + sy) * 0.5f);
}

SvgTransform ParseSvgTransform(std::string_view attr) {
  SvgTransform acc = SvgTransform::identity();
  size_t pos = 0;
  while (pos < attr.size()) {
    while (pos < attr.size() &&
           (std::isspace(static_cast<unsigned char>(attr[pos])) || attr[pos] == ',')) {
      ++pos;
    }
    size_t lp = attr.find('(', pos);
    if (lp == std::string_view::npos) break;
    size_t rp = attr.find(')', lp + 1);
    if (rp == std::string_view::npos) break;
    std::string fn = ToLowerAscii(TrimAscii(attr.substr(pos, lp - pos)));
    auto nums = ParseNumberList(attr.substr(lp + 1, rp - lp - 1));
    pos = rp + 1;

    SvgTransform step = SvgTransform::identity();
    if (fn == "translate" && !nums.empty()) {
      step = SvgTransform::translate(nums[0], nums.size() >= 2 ? nums[1] : 0.0f);
    } else if (fn == "scale" && !nums.empty()) {
      step = SvgTransform::scale(nums[0], nums.size() >= 2 ? nums[1] : nums[0]);
    } else if (fn == "rotate" && !nums.empty()) {
      float cx = nums.size() >= 3 ? nums[1] : 0.0f;
      float cy = nums.size() >= 3 ? nums[2] : 0.0f;
      step = SvgTransform::rotate(nums[0], cx, cy);
    } else if (fn == "skewx" && !nums.empty()) {
      step = {1.0f, 0.0f, std::tan(nums[0] * (kPi / 180.0f)), 1.0f, 0.0f, 0.0f};
    } else if (fn == "skewy" && !nums.empty()) {
      step = {1.0f, std::tan(nums[0] * (kPi / 180.0f)), 0.0f, 1.0f, 0.0f, 0.0f};
    } else if (fn == "matrix" && nums.size() >= 6) {
      step = {nums[0], nums[1], nums[2], nums[3], nums[4], nums[5]};
    }
    acc = SvgTransform::multiply(acc, step);
  }
  return acc;
}

std::vector<SvgPathCommand> ParseSvgPathData(std::string_view d) {
  std::vector<SvgPathCommand> cmds;
  size_t i = 0;
  const size_t n = d.size();

  auto skipSep = [&]() {
    while (i < n && (std::isspace(static_cast<unsigned char>(d[i])) || d[i] == ',')) {
      ++i;
    }
  };

  auto readFloat = [&](float& out) -> bool {
    skipSep();
    if (i >= n) return false;
    // Читаем ровно одно число с плавающей точкой (учитывая слипшиеся 10-20 и .5.5)
    size_t start = i;
    if (d[i] == '+' || d[i] == '-') ++i;
    bool hasDigits = false;
    while (i < n && std::isdigit(static_cast<unsigned char>(d[i]))) {
      hasDigits = true;
      ++i;
    }
    if (i < n && d[i] == '.') {
      ++i;
      while (i < n && std::isdigit(static_cast<unsigned char>(d[i]))) {
        hasDigits = true;
        ++i;
      }
    }
    if (!hasDigits) {
      i = start;
      return false;
    }
    if (i < n && (d[i] == 'e' || d[i] == 'E')) {
      size_t expPos = i++;
      if (i < n && (d[i] == '+' || d[i] == '-')) ++i;
      bool hasExp = false;
      while (i < n && std::isdigit(static_cast<unsigned char>(d[i]))) {
        hasExp = true;
        ++i;
      }
      if (!hasExp) i = expPos;
    }
    std::string tok(d.substr(start, i - start));
    out = std::strtof(tok.c_str(), nullptr);
    return std::isfinite(out);
  };

  auto readFlag = [&](float& out) -> bool {
    skipSep();
    if (i < n && (d[i] == '0' || d[i] == '1')) {
      out = (d[i++] == '1') ? 1.0f : 0.0f;
      return true;
    }
    return false;
  };

  auto argCountFor = [](char c) -> int {
    switch (std::toupper(static_cast<unsigned char>(c))) {
      case 'Z': return 0;
      case 'H':
      case 'V': return 1;
      case 'M':
      case 'L':
      case 'T': return 2;
      case 'S':
      case 'Q': return 4;
      case 'C': return 6;
      case 'A': return 7;
      default: return -1;
    }
  };

  char currentCmd = 0;
  while (i < n) {
    skipSep();
    if (i >= n) break;
    if (std::isalpha(static_cast<unsigned char>(d[i]))) {
      currentCmd = d[i++];
    } else if (currentCmd == 0) {
      break;
    } else if (currentCmd == 'M') {
      currentCmd = 'L';
    } else if (currentCmd == 'm') {
      currentCmd = 'l';
    }

    int argc = argCountFor(currentCmd);
    if (argc < 0) break;
    if (argc == 0) {
      cmds.push_back({currentCmd, {}});
      currentCmd = 0;
      continue;
    }
    std::vector<float> args;
    args.reserve(static_cast<size_t>(argc));
    bool ok = true;
    for (int k = 0; k < argc; ++k) {
      float v = 0.0f;
      // В команде A/a аргументы 3 и 4 — односимвольные флаги (large-arc, sweep)
      bool got = ((currentCmd == 'A' || currentCmd == 'a') && (k == 3 || k == 4))
                     ? readFlag(v)
                     : readFloat(v);
      if (!got) {
        ok = false;
        break;
      }
      args.push_back(v);
    }
    if (!ok) break;
    cmds.push_back({currentCmd, std::move(args)});
  }
  return cmds;
}

std::vector<SvgSubpath> FlattenSvgPath(std::string_view d) {
  auto cmds = ParseSvgPathData(d);
  std::vector<SvgSubpath> paths;
  SvgPoint cur{0.0f, 0.0f};
  SvgPoint start{0.0f, 0.0f};
  SvgPoint lastCtrl{0.0f, 0.0f};
  char prevCmd = 0;

  auto ensurePath = [&]() -> SvgSubpath& {
    if (paths.empty()) {
      paths.push_back({{cur}, false});
    }
    return paths.back();
  };

  for (const auto& c : cmds) {
    bool rel = std::islower(static_cast<unsigned char>(c.cmd)) != 0;
    char uc = static_cast<char>(std::toupper(static_cast<unsigned char>(c.cmd)));
    const auto& a = c.args;

    switch (uc) {
      case 'M': {
        SvgPoint p{a[0] + (rel ? cur.x : 0.0f), a[1] + (rel ? cur.y : 0.0f)};
        cur = p;
        start = p;
        paths.push_back({{p}, false});
        lastCtrl = cur;
        break;
      }
      case 'L': {
        SvgPoint p{a[0] + (rel ? cur.x : 0.0f), a[1] + (rel ? cur.y : 0.0f)};
        ensurePath().points.push_back(p);
        cur = p;
        lastCtrl = cur;
        break;
      }
      case 'H': {
        SvgPoint p{a[0] + (rel ? cur.x : 0.0f), cur.y};
        ensurePath().points.push_back(p);
        cur = p;
        lastCtrl = cur;
        break;
      }
      case 'V': {
        SvgPoint p{cur.x, a[0] + (rel ? cur.y : 0.0f)};
        ensurePath().points.push_back(p);
        cur = p;
        lastCtrl = cur;
        break;
      }
      case 'C': {
        SvgPoint c1{a[0] + (rel ? cur.x : 0.0f), a[1] + (rel ? cur.y : 0.0f)};
        SvgPoint c2{a[2] + (rel ? cur.x : 0.0f), a[3] + (rel ? cur.y : 0.0f)};
        SvgPoint p{a[4] + (rel ? cur.x : 0.0f), a[5] + (rel ? cur.y : 0.0f)};
        AppendCubicBezier(ensurePath().points, cur, c1, c2, p);
        lastCtrl = c2;
        cur = p;
        break;
      }
      case 'S': {
        SvgPoint c1 = (prevCmd == 'C' || prevCmd == 'S')
                          ? SvgPoint{2.0f * cur.x - lastCtrl.x, 2.0f * cur.y - lastCtrl.y}
                          : cur;
        SvgPoint c2{a[0] + (rel ? cur.x : 0.0f), a[1] + (rel ? cur.y : 0.0f)};
        SvgPoint p{a[2] + (rel ? cur.x : 0.0f), a[3] + (rel ? cur.y : 0.0f)};
        AppendCubicBezier(ensurePath().points, cur, c1, c2, p);
        lastCtrl = c2;
        cur = p;
        break;
      }
      case 'Q': {
        SvgPoint c1{a[0] + (rel ? cur.x : 0.0f), a[1] + (rel ? cur.y : 0.0f)};
        SvgPoint p{a[2] + (rel ? cur.x : 0.0f), a[3] + (rel ? cur.y : 0.0f)};
        AppendQuadBezier(ensurePath().points, cur, c1, p);
        lastCtrl = c1;
        cur = p;
        break;
      }
      case 'T': {
        SvgPoint c1 = (prevCmd == 'Q' || prevCmd == 'T')
                          ? SvgPoint{2.0f * cur.x - lastCtrl.x, 2.0f * cur.y - lastCtrl.y}
                          : cur;
        SvgPoint p{a[0] + (rel ? cur.x : 0.0f), a[1] + (rel ? cur.y : 0.0f)};
        AppendQuadBezier(ensurePath().points, cur, c1, p);
        lastCtrl = c1;
        cur = p;
        break;
      }
      case 'A': {
        SvgPoint p{a[5] + (rel ? cur.x : 0.0f), a[6] + (rel ? cur.y : 0.0f)};
        AppendSvgArc(ensurePath().points, cur, a[0], a[1], a[2],
                     a[3] != 0.0f, a[4] != 0.0f, p);
        cur = p;
        lastCtrl = cur;
        break;
      }
      case 'Z': {
        if (!paths.empty()) {
          paths.back().closed = true;
        }
        cur = start;
        lastCtrl = cur;
        break;
      }
      default:
        break;
    }
    prevCmd = uc;
  }
  return paths;
}

void ResolveSvgIntrinsicSize(const dom::Element& svgEl, float& outW, float& outH) {
  float attrW = ParseLengthAttr(svgEl.getAttribute("width"), 0.0f);
  float attrH = ParseLengthAttr(svgEl.getAttribute("height"), 0.0f);
  float vbW = 0.0f, vbH = 0.0f;
  std::string vb = svgEl.getAttribute("viewBox");
  if (vb.empty()) vb = svgEl.getAttribute("viewbox");
  if (!vb.empty()) {
    auto nums = ParseNumberList(vb);
    if (nums.size() >= 4 && nums[2] > 0.0f && nums[3] > 0.0f) {
      vbW = nums[2];
      vbH = nums[3];
    }
  }
  if (attrW > 0.0f && attrH > 0.0f) {
    outW = attrW;
    outH = attrH;
  } else if (attrW > 0.0f && vbW > 0.0f) {
    outW = attrW;
    outH = attrW * (vbH / vbW);
  } else if (attrH > 0.0f && vbH > 0.0f) {
    outW = attrH * (vbW / vbH);
    outH = attrH;
  } else if (vbW > 0.0f && vbH > 0.0f) {
    outW = vbW;
    outH = vbH;
  } else {
    outW = attrW > 0.0f ? attrW : 300.0f;
    outH = attrH > 0.0f ? attrH : 150.0f;
  }
}

SvgRasterResult RenderSvgElement(const dom::Element& svgEl,
                                 int targetWidth, int targetHeight) {
  float natW = 300.0f, natH = 150.0f;
  ResolveSvgIntrinsicSize(svgEl, natW, natH);
  int w = (targetWidth > 0) ? targetWidth : std::max(1, static_cast<int>(std::lround(natW)));
  int h = (targetHeight > 0) ? targetHeight : std::max(1, static_cast<int>(std::lround(natH)));
  w = std::clamp(w, 1, 2048);
  h = std::clamp(h, 1, 2048);

  webrender::swgl::Framebuffer fb(w, h);
  fb.clear({0.0f, 0.0f, 0.0f, 0.0f});

  SvgPaintState rootState;
  std::string vb = svgEl.getAttribute("viewBox");
  if (vb.empty()) vb = svgEl.getAttribute("viewbox");
  if (!vb.empty()) {
    auto nums = ParseNumberList(vb);
    if (nums.size() >= 4 && nums[2] > 0.0f && nums[3] > 0.0f) {
      float sx = static_cast<float>(w) / nums[2];
      float sy = static_cast<float>(h) / nums[3];
      rootState.transform = SvgTransform::multiply(
          SvgTransform::scale(sx, sy),
          SvgTransform::translate(-nums[0], -nums[1]));
    }
  }

  RenderSvgNodeRec(svgEl, rootState, fb);

  SvgRasterResult res;
  res.width = w;
  res.height = h;
  res.rgba.assign(fb.data(), fb.data() + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
  return res;
}

SvgRasterResult RenderSvgMarkup(std::string_view svgXml,
                                int targetWidth, int targetHeight) {
  auto doc = dom::ParseHtmlDocument(svgXml, "about:svg");
  if (!doc) return {};
  auto svgs = doc->getElementsByTagName("svg");
  if (svgs.empty() || !svgs[0]) return {};
  return RenderSvgElement(*svgs[0], targetWidth, targetHeight);
}

}  // namespace layout::svg

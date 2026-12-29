/* MPL 2.0 - webrender/pdf_export
 *
 * Реализация векторного экспортёра PDF 1.4 из BuiltDisplayList и ResourceStore.
 * Поддерживает постраничное разбиение, все примитивы DisplayItem,
 * клипы, стеки трансформаций, Image XObject с альфа-композитингом и сжатием zlib.
 */
#include "webrender/pdf_export.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <zlib.h>

namespace webrender::pdf {

namespace {

constexpr float kBezierKappa = 0.55228475f;
constexpr size_t kMaxPdfPages = 500;
constexpr size_t kMaxImageDimension = 4096;

float Clamp01(float v) noexcept {
  if (!std::isfinite(v)) return 0.0f;
  return std::clamp(v, 0.0f, 1.0f);
}

bool IsFinitePos(float v) noexcept {
  return std::isfinite(v) && v > 0.0f;
}

std::string FormatNum(float v, int precision = 2) {
  if (!std::isfinite(v)) return "0";
  if (std::fabs(v) < 1e-6f) v = 0.0f;
  char buf[48];
  if (precision == 2) {
    std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(v));
  } else {
    std::snprintf(buf, sizeof(buf), "%.3f", static_cast<double>(v));
  }
  std::string s(buf);
  auto dot = s.find('.');
  if (dot != std::string::npos) {
    while (s.size() > dot + 2 && s.back() == '0') s.pop_back();
    if (s.back() == '.') s.push_back('0');
  }
  if (s == "-0.0" || s == "-0.00" || s == "-0") s = "0";
  return s;
}

std::string FormatColor(ColorF c) {
  float r = Clamp01(c.r);
  float g = Clamp01(c.g);
  float b = Clamp01(c.b);
  return FormatNum(r, 3) + " " + FormatNum(g, 3) + " " + FormatNum(b, 3);
}

// Ключ ExtGState для заданной прозрачности (1..1000).
int AlphaKey(float alpha) noexcept {
  int k = static_cast<int>(std::round(Clamp01(alpha) * 1000.0f));
  return std::clamp(k, 1, 1000);
}

std::string FormatColorOp(ColorF c, bool stroke, std::set<int>& usedAlphas) {
  std::string out;
  float a = Clamp01(c.a);
  if (a < 0.999f) {
    int key = AlphaKey(a);
    usedAlphas.insert(key);
    out += "/GS" + std::to_string(key) + " gs\n";
  }
  out += FormatColor(c);
  out += stroke ? " RG\n" : " rg\n";
  return out;
}

std::string EscapePdfString(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 8);
  for (unsigned char ch : text) {
    if (ch == '(' || ch == ')' || ch == '\\') {
      out.push_back('\\');
      out.push_back(static_cast<char>(ch));
    } else if (ch >= 0x20 && ch <= 0x7E) {
      out.push_back(static_cast<char>(ch));
    } else if (ch == '\t') {
      out.push_back(' ');
    }
  }
  return out;
}

std::string EscapePdfMetadata(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 16);
  for (unsigned char ch : text) {
    if (ch < 0x20 || ch > 0x7E) continue;
    if (ch == '(' || ch == ')' || ch == '\\') {
      out.push_back('\\');
    }
    out.push_back(static_cast<char>(ch));
  }
  if (out.empty()) out = "Untitled";
  return out;
}

// Аппроксимация скруглённого прямоугольника 4 дугами кубических кривых Безье.
std::string BuildRoundedRectPath(const LayoutRect& r, const BorderRadius& rad,
                                 bool reverseWinding = false) {
  if (r.isEmpty()) return "";
  float w = r.width;
  float h = r.height;
  float maxR = std::min(w, h) * 0.5f;
  float tl = std::clamp(rad.topLeft, 0.0f, maxR);
  float tr = std::clamp(rad.topRight, 0.0f, maxR);
  float br = std::clamp(rad.bottomRight, 0.0f, maxR);
  float bl = std::clamp(rad.bottomLeft, 0.0f, maxR);

  if (tl <= 1e-4f && tr <= 1e-4f && br <= 1e-4f && bl <= 1e-4f) {
    return FormatNum(r.x) + " " + FormatNum(r.y) + " " + FormatNum(w) + " " +
           FormatNum(h) + " re";
  }

  const float k = kBezierKappa;
  float x0 = r.x;
  float y0 = r.y;
  float x1 = r.right();
  float y1 = r.bottom();

  std::string p;
  p.reserve(320);
  if (!reverseWinding) {
    p += FormatNum(x0 + tl) + " " + FormatNum(y0) + " m\n";
    if (tr > 0.0f) {
      p += FormatNum(x1 - tr) + " " + FormatNum(y0) + " l\n";
      p += FormatNum(x1 - tr * (1.0f - k)) + " " + FormatNum(y0) + " " +
           FormatNum(x1) + " " + FormatNum(y0 + tr * (1.0f - k)) + " " +
           FormatNum(x1) + " " + FormatNum(y0 + tr) + " c\n";
    } else {
      p += FormatNum(x1) + " " + FormatNum(y0) + " l\n";
    }
    if (br > 0.0f) {
      p += FormatNum(x1) + " " + FormatNum(y1 - br) + " l\n";
      p += FormatNum(x1) + " " + FormatNum(y1 - br * (1.0f - k)) + " " +
           FormatNum(x1 - br * (1.0f - k)) + " " + FormatNum(y1) + " " +
           FormatNum(x1 - br) + " " + FormatNum(y1) + " c\n";
    } else {
      p += FormatNum(x1) + " " + FormatNum(y1) + " l\n";
    }
    if (bl > 0.0f) {
      p += FormatNum(x0 + bl) + " " + FormatNum(y1) + " l\n";
      p += FormatNum(x0 + bl * (1.0f - k)) + " " + FormatNum(y1) + " " +
           FormatNum(x0) + " " + FormatNum(y1 - bl * (1.0f - k)) + " " +
           FormatNum(x0) + " " + FormatNum(y1 - bl) + " c\n";
    } else {
      p += FormatNum(x0) + " " + FormatNum(y1) + " l\n";
    }
    if (tl > 0.0f) {
      p += FormatNum(x0) + " " + FormatNum(y0 + tl) + " l\n";
      p += FormatNum(x0) + " " + FormatNum(y0 + tl * (1.0f - k)) + " " +
           FormatNum(x0 + tl * (1.0f - k)) + " " + FormatNum(y0) + " " +
           FormatNum(x0 + tl) + " " + FormatNum(y0) + " c\n";
    } else {
      p += FormatNum(x0) + " " + FormatNum(y0) + " l\n";
    }
    p += "h\n";
  } else {
    // Обратное направление обхода (против часовой) для колец и вырезов.
    p += FormatNum(x0 + tl) + " " + FormatNum(y0) + " m\n";
    if (tl > 0.0f) {
      p += FormatNum(x0 + tl * (1.0f - k)) + " " + FormatNum(y0) + " " +
           FormatNum(x0) + " " + FormatNum(y0 + tl * (1.0f - k)) + " " +
           FormatNum(x0) + " " + FormatNum(y0 + tl) + " c\n";
    }
    p += FormatNum(x0) + " " + FormatNum(y1 - bl) + " l\n";
    if (bl > 0.0f) {
      p += FormatNum(x0) + " " + FormatNum(y1 - bl * (1.0f - k)) + " " +
           FormatNum(x0 + bl * (1.0f - k)) + " " + FormatNum(y1) + " " +
           FormatNum(x0 + bl) + " " + FormatNum(y1) + " c\n";
    }
    p += FormatNum(x1 - br) + " " + FormatNum(y1) + " l\n";
    if (br > 0.0f) {
      p += FormatNum(x1 - br * (1.0f - k)) + " " + FormatNum(y1) + " " +
           FormatNum(x1) + " " + FormatNum(y1 - br * (1.0f - k)) + " " +
           FormatNum(x1) + " " + FormatNum(y1 - br) + " c\n";
    }
    p += FormatNum(x1) + " " + FormatNum(y0 + tr) + " l\n";
    if (tr > 0.0f) {
      p += FormatNum(x1) + " " + FormatNum(y0 + tr * (1.0f - k)) + " " +
           FormatNum(x1 - tr * (1.0f - k)) + " " + FormatNum(y0) + " " +
           FormatNum(x1 - tr) + " " + FormatNum(y0) + " c\n";
    }
    p += "h\n";
  }
  return p;
}

std::string BuildEllipsePath(float cx, float cy, float rx, float ry) {
  if (!IsFinitePos(rx) || !IsFinitePos(ry)) return "";
  const float k = kBezierKappa;
  float ox = rx * k;
  float oy = ry * k;
  std::string p;
  p.reserve(260);
  p += FormatNum(cx + rx) + " " + FormatNum(cy) + " m\n";
  p += FormatNum(cx + rx) + " " + FormatNum(cy + oy) + " " +
       FormatNum(cx + ox) + " " + FormatNum(cy + ry) + " " +
       FormatNum(cx) + " " + FormatNum(cy + ry) + " c\n";
  p += FormatNum(cx - ox) + " " + FormatNum(cy + ry) + " " +
       FormatNum(cx - rx) + " " + FormatNum(cy + oy) + " " +
       FormatNum(cx - rx) + " " + FormatNum(cy) + " c\n";
  p += FormatNum(cx - rx) + " " + FormatNum(cy - oy) + " " +
       FormatNum(cx - ox) + " " + FormatNum(cy - ry) + " " +
       FormatNum(cx) + " " + FormatNum(cy - ry) + " c\n";
  p += FormatNum(cx + ox) + " " + FormatNum(cy - ry) + " " +
       FormatNum(cx + rx) + " " + FormatNum(cy - oy) + " " +
       FormatNum(cx + rx) + " " + FormatNum(cy) + " c\n";
  p += "h\n";
  return p;
}

std::vector<GradientStop> NormalizeStops(const std::vector<GradientStop>& stops) {
  std::vector<GradientStop> valid;
  valid.reserve(stops.size());
  for (const auto& s : stops) {
    if (!std::isfinite(s.offset) || !std::isfinite(s.color.r) ||
        !std::isfinite(s.color.g) || !std::isfinite(s.color.b) ||
        !std::isfinite(s.color.a)) {
      continue;
    }
    GradientStop ns = s;
    ns.offset = Clamp01(ns.offset);
    ns.color.r = Clamp01(ns.color.r);
    ns.color.g = Clamp01(ns.color.g);
    ns.color.b = Clamp01(ns.color.b);
    ns.color.a = Clamp01(ns.color.a);
    valid.push_back(ns);
  }
  std::stable_sort(valid.begin(), valid.end(),
                   [](const GradientStop& a, const GradientStop& b) {
                     return a.offset < b.offset;
                   });
  return valid;
}

ColorF SampleGradientStops(const std::vector<GradientStop>& stops, float t) {
  if (stops.empty()) return ColorF::transparent();
  if (stops.size() == 1) return stops.front().color;
  if (t <= stops.front().offset) return stops.front().color;
  if (t >= stops.back().offset) return stops.back().color;
  for (size_t i = 1; i < stops.size(); ++i) {
    if (t <= stops[i].offset) {
      float span = stops[i].offset - stops[i - 1].offset;
      float frac = span > 1e-6f ? (t - stops[i - 1].offset) / span : 0.0f;
      const ColorF& a = stops[i - 1].color;
      const ColorF& b = stops[i].color;
      return {a.r + (b.r - a.r) * frac, a.g + (b.g - a.g) * frac,
              a.b + (b.b - a.b) * frac, a.a + (b.a - a.a) * frac};
    }
  }
  return stops.back().color;
}

std::string BuildDashPattern(BorderStyle style) {
  if (style == BorderStyle::Dashed) {
    static constexpr char kDash[] = "[4 2] 0 d\n";
    return kDash;
  }
  if (style == BorderStyle::Dotted) {
    static constexpr char kDot[] = "[1 2] 0 d\n";
    return kDot;
  }
  return "";
}

// Преобразование RGBA8-изображения в RGB8 с альфа-композитингом на белый фон.
std::vector<uint8_t> CompositeRgbaOnWhite(const ImageResource& img,
                                          int& outW, int& outH) {
  outW = img.width;
  outH = img.height;
  if (outW <= 0 || outH <= 0) return {};
  size_t pixelCount =
      static_cast<size_t>(outW) * static_cast<size_t>(outH);
  if (img.rgba.size() < pixelCount * 4) return {};

  std::vector<uint8_t> rgb(pixelCount * 3);
  for (size_t i = 0; i < pixelCount; ++i) {
    uint32_t r = img.rgba[i * 4 + 0];
    uint32_t g = img.rgba[i * 4 + 1];
    uint32_t b = img.rgba[i * 4 + 2];
    uint32_t a = img.rgba[i * 4 + 3];
    uint32_t oa = 255u - a;
    rgb[i * 3 + 0] =
        static_cast<uint8_t>((r * a + 255u * oa + 127u) / 255u);
    rgb[i * 3 + 1] =
        static_cast<uint8_t>((g * a + 255u * oa + 127u) / 255u);
    rgb[i * 3 + 2] =
        static_cast<uint8_t>((b * a + 255u * oa + 127u) / 255u);
  }
  return rgb;
}

// Сжатие потока через zlib (compress2). Возвращает исходные данные при ошибке.
std::vector<uint8_t> CompressFlate(const std::vector<uint8_t>& raw,
                                   bool& compressedOut) noexcept {
  compressedOut = false;
  if (raw.empty()) return {};
  if constexpr (sizeof(size_t) > sizeof(uLong)) {
    if (raw.size() > static_cast<size_t>(std::numeric_limits<uLong>::max())) {
      return raw;
    }
  }
  uLong srcLen = static_cast<uLong>(raw.size());
  uLongf destLen = compressBound(srcLen);
  try {
    std::vector<uint8_t> out(static_cast<size_t>(destLen));
    int rc = compress2(out.data(), &destLen, raw.data(), srcLen,
                       Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK) return raw;
    out.resize(static_cast<size_t>(destLen));
    compressedOut = true;
    return out;
  } catch (...) {
    return raw;
  }
}

struct PdfWriter {
  std::vector<uint8_t> data;

  void AppendRaw(const void* ptr, size_t len) {
    if (len == 0) return;
    const auto* p = static_cast<const uint8_t*>(ptr);
    data.insert(data.end(), p, p + len);
  }

  void Append(const std::string& s) { AppendRaw(s.data(), s.size()); }

  void AppendBytes(const std::vector<uint8_t>& v) {
    if (!v.empty()) AppendRaw(v.data(), v.size());
  }
};

struct EncodedStream {
  std::vector<uint8_t> bytes;
  bool compressed{false};
};

EncodedStream EncodeStream(const std::string& rawText, bool compress) {
  EncodedStream es;
  std::vector<uint8_t> raw(rawText.begin(), rawText.end());
  if (compress) {
    bool did = false;
    std::vector<uint8_t> comp = CompressFlate(raw, did);
    if (did) {
      es.bytes = std::move(comp);
      es.compressed = true;
      return es;
    }
  }
  es.bytes = std::move(raw);
  es.compressed = false;
  return es;
}

bool WriteFileAtomic(const std::string& path,
                     const std::vector<uint8_t>& bytes) {
  if (path.empty()) return false;
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) return false;
  if (!bytes.empty()) {
    ofs.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
  }
  ofs.flush();
  return ofs.good();
}

}  // namespace

PdfExportResult ExportDisplayListToPdf(const BuiltDisplayList& dl,
                                       const ResourceStore& resources,
                                       const PdfPageOptions& opts) {
  PdfExportResult result;

  const float pageW =
      (std::isfinite(opts.pageWidthPt) && opts.pageWidthPt > 1.0f)
          ? std::clamp(opts.pageWidthPt, 1.0f, 14400.0f)
          : 595.28f;
  const float pageH =
      (std::isfinite(opts.pageHeightPt) && opts.pageHeightPt > 1.0f)
          ? std::clamp(opts.pageHeightPt, 1.0f, 14400.0f)
          : 841.89f;
  const float scale =
      (std::isfinite(opts.cssPxToPt) && opts.cssPxToPt > 0.001f)
          ? std::clamp(opts.cssPxToPt, 0.001f, 1000.0f)
          : 0.75f;
  const float rawMargin = std::isfinite(opts.marginPt)
                              ? std::max(0.0f, opts.marginPt)
                              : 0.0f;
  const float marginX = std::min(rawMargin, pageW * 0.4f);
  const float marginY = std::min(rawMargin, pageH * 0.4f);
  const float printableH = std::max(1.0f, pageH - 2.0f * marginY);
  const float pageBreakCssH = std::max(1.0f, printableH / scale);

  // Определяем высоту всего содержимого в CSS-пикселях для разбиения на страницы.
  float contentCssH = 0.0f;
  if (std::isfinite(dl.contentSize.height) && dl.contentSize.height > 0.0f) {
    contentCssH = dl.contentSize.height;
  } else {
    contentCssH = pageBreakCssH;
    for (const auto& item : dl.items) {
      if (const auto* r = std::get_if<RectItem>(&item)) {
        if (std::isfinite(r->bounds.bottom())) {
          contentCssH = std::max(contentCssH, r->bounds.bottom());
        }
      } else if (const auto* t = std::get_if<TextItem>(&item)) {
        if (std::isfinite(t->origin.y + t->fontSize * 1.25f)) {
          contentCssH =
              std::max(contentCssH, t->origin.y + t->fontSize * 1.25f);
        }
      }
    }
  }

  if (!std::isfinite(contentCssH) || contentCssH <= 0.0f) {
    contentCssH = pageBreakCssH;
  }
  size_t pageCount = 1;
  if (contentCssH > pageBreakCssH) {
    double pages = std::ceil(static_cast<double>(contentCssH) /
                             static_cast<double>(pageBreakCssH));
    if (pages < 1.0) pages = 1.0;
    if (pages > static_cast<double>(kMaxPdfPages)) {
      pages = static_cast<double>(kMaxPdfPages);
    }
    pageCount = static_cast<size_t>(pages);
  }
  pageCount = std::clamp<size_t>(pageCount, 1, kMaxPdfPages);

  // Подготовка XObject-изображений из ResourceStore (с дедупликацией по ImageKey).
  std::unordered_map<uint64_t, size_t> imageIndexMap;
  std::vector<std::string> imageNames;
  std::vector<std::pair<int, int>> imageDimensions;
  std::vector<EncodedStream> imageObjects;

  for (const auto& item : dl.items) {
    const auto* img = std::get_if<ImageItem>(&item);
    if (!img || !img->imageKey.valid()) continue;
    if (imageIndexMap.find(img->imageKey.id) != imageIndexMap.end()) continue;

    const ImageResource* res = resources.getImage(img->imageKey);
    if (!res || res->width <= 0 || res->height <= 0) continue;
    if (static_cast<size_t>(res->width) > kMaxImageDimension ||
        static_cast<size_t>(res->height) > kMaxImageDimension) {
      continue;
    }

    int outW = 0;
    int outH = 0;
    std::vector<uint8_t> rgb = CompositeRgbaOnWhite(*res, outW, outH);
    if (outW <= 0 || outH <= 0 || rgb.empty()) continue;

    size_t idx = imageObjects.size();
    imageIndexMap[img->imageKey.id] = idx;
    imageNames.push_back("/Im" + std::to_string(idx + 1));
    imageDimensions.emplace_back(outW, outH);

    EncodedStream es;
    if (opts.compressStreams) {
      bool did = false;
      std::vector<uint8_t> comp = CompressFlate(rgb, did);
      if (did) {
        es.bytes = std::move(comp);
        es.compressed = true;
      } else {
        es.bytes = std::move(rgb);
      }
    } else {
      es.bytes = std::move(rgb);
    }
    imageObjects.push_back(std::move(es));
  }
  result.imageCount = imageObjects.size();

  // Генерация контентных потоков страниц и сбор используемых ключей прозрачности.
  std::vector<EncodedStream> pageObjects;
  pageObjects.reserve(pageCount);
  std::set<int> usedAlphas;

  enum class FrameKind : uint8_t { Clip, Stacking };

  for (size_t pageIdx = 0; pageIdx < pageCount; ++pageIdx) {
    const float pageTopCss = static_cast<float>(pageIdx) * pageBreakCssH;
    const float pageShiftCss = -pageTopCss;
    // Базовая матрица страницы: сдвиг в область печати, CSS px -> pt, Y вниз.
    const float ty = pageH - marginY + pageShiftCss * scale;

    std::string cs;
    cs.reserve(16384);
    cs += "q\n";
    cs += FormatNum(scale, 4) + " 0 0 " + FormatNum(-scale, 4) + " " +
          FormatNum(marginX) + " " + FormatNum(ty) + " cm\n";

    std::vector<FrameKind> frameStack;
    frameStack.reserve(16);

    for (const auto& item : dl.items) {
      if (const auto* r = std::get_if<RectItem>(&item)) {
        if (r->bounds.isEmpty() || Clamp01(r->color.a) <= 0.0f) continue;
        cs += "q\n";
        cs += FormatColorOp(r->color, false, usedAlphas);
        cs += BuildRoundedRectPath(r->bounds, r->radius, false);
        cs += "f\nQ\n";
        continue;
      }

      if (const auto* bd = std::get_if<BorderItem>(&item)) {
        const LayoutRect& r = bd->bounds;
        if (r.isEmpty()) continue;

        auto drawSide = [&](const BorderSideSpec& side, const LayoutRect& strip,
                            float x0, float y0, float x1, float y1) {
          if (side.width <= 0.0f || side.style == BorderStyle::None ||
              Clamp01(side.color.a) <= 0.0f) {
            return;
          }
          if (side.style == BorderStyle::Solid ||
              side.style == BorderStyle::Double) {
            if (side.width > 1.5f) {
              cs += "q\n";
              cs += FormatColorOp(side.color, false, usedAlphas);
              cs += BuildRoundedRectPath(strip, {}, false);
              cs += "f\nQ\n";
            } else {
              cs += "q\n";
              cs += FormatColorOp(side.color, true, usedAlphas);
              cs += FormatNum(side.width) + " w\n";
              cs += FormatNum(x0) + " " + FormatNum(y0) + " m " +
                    FormatNum(x1) + " " + FormatNum(y1) + " l S\n";
              cs += "Q\n";
            }
          } else {
            cs += "q\n";
            cs += FormatColorOp(side.color, true, usedAlphas);
            cs += FormatNum(side.width) + " w\n";
            cs += BuildDashPattern(side.style);
            cs += FormatNum(x0) + " " + FormatNum(y0) + " m " +
                  FormatNum(x1) + " " + FormatNum(y1) + " l S\n";
            cs += "[] 0 d\nQ\n";
          }
        };

        const bool sameSolid =
            !bd->radius.isZero() && bd->top.style == BorderStyle::Solid &&
            bd->right.style == BorderStyle::Solid &&
            bd->bottom.style == BorderStyle::Solid &&
            bd->left.style == BorderStyle::Solid &&
            bd->top.width > 0.0f && bd->top.width == bd->right.width &&
            bd->top.width == bd->bottom.width &&
            bd->top.width == bd->left.width;

        if (sameSolid) {
          float bw = bd->top.width;
          LayoutRect inner{r.x + bw, r.y + bw,
                           std::max(0.0f, r.width - 2.0f * bw),
                           std::max(0.0f, r.height - 2.0f * bw)};
          BorderRadius innerRad{
              std::max(0.0f, bd->radius.topLeft - bw),
              std::max(0.0f, bd->radius.topRight - bw),
              std::max(0.0f, bd->radius.bottomRight - bw),
              std::max(0.0f, bd->radius.bottomLeft - bw)};
          cs += "q\n";
          cs += FormatColorOp(bd->top.color, false, usedAlphas);
          cs += BuildRoundedRectPath(r, bd->radius, false);
          if (!inner.isEmpty()) {
            cs += BuildRoundedRectPath(inner, innerRad, true);
          }
          cs += "f*\nQ\n";
        } else {
          drawSide(bd->top, {r.x, r.y, r.width, bd->top.width}, r.x, r.y,
                   r.right(), r.y);
          drawSide(bd->right,
                   {r.right() - bd->right.width, r.y, bd->right.width,
                    r.height},
                   r.right(), r.y, r.right(), r.bottom());
          drawSide(bd->bottom,
                   {r.x, r.bottom() - bd->bottom.width, r.width,
                    bd->bottom.width},
                   r.x, r.bottom(), r.right(), r.bottom());
          drawSide(bd->left, {r.x, r.y, bd->left.width, r.height}, r.x, r.y,
                   r.x, r.bottom());
        }
        continue;
      }

      if (const auto* sh = std::get_if<BoxShadowItem>(&item)) {
        if (Clamp01(sh->color.a) <= 0.0f || sh->boxBounds.isEmpty()) continue;
        const float blur = std::max(0.0f, sh->blurRadius);
        const float spread = sh->spreadRadius;
        LayoutRect base{
            sh->boxBounds.x + sh->offset.x - spread,
            sh->boxBounds.y + sh->offset.y - spread,
            sh->boxBounds.width + 2.0f * spread,
            sh->boxBounds.height + 2.0f * spread,
        };
        if (base.isEmpty()) continue;

        const int layers = 4;
        for (int i = layers - 1; i >= 0; --i) {
          float t = static_cast<float>(i) / static_cast<float>(layers);
          float grow = blur * (0.25f + 0.75f * t);
          LayoutRect r{base.x - grow, base.y - grow,
                       base.width + 2.0f * grow, base.height + 2.0f * grow};
          if (r.isEmpty()) continue;
          ColorF c = sh->color;
          c.a = Clamp01(c.a * (0.28f - 0.04f * static_cast<float>(i)));
          if (c.a <= 0.001f) continue;

          cs += "q\n";
          if (!sh->inset) {
            cs += BuildRoundedRectPath(r, sh->borderRadius, false);
            cs += BuildRoundedRectPath(sh->boxBounds, sh->borderRadius, true);
            cs += "W* n\n";
            cs += FormatColorOp(c, false, usedAlphas);
            cs += BuildRoundedRectPath(r, sh->borderRadius, false);
            cs += "f\n";
          } else {
            cs += BuildRoundedRectPath(sh->boxBounds, sh->borderRadius, false);
            cs += "W n\n";
            cs += FormatColorOp(c, false, usedAlphas);
            cs += BuildRoundedRectPath(r, sh->borderRadius, false);
            cs += "f\n";
          }
          cs += "Q\n";
        }
        continue;
      }

      if (const auto* lg = std::get_if<LinearGradientItem>(&item)) {
        if (lg->bounds.isEmpty()) continue;
        std::vector<GradientStop> stops = NormalizeStops(lg->stops);
        if (stops.empty()) continue;
        cs += "q\n";
        cs += BuildRoundedRectPath(lg->bounds, lg->radius, false);
        cs += "W n\n";
        if (stops.size() == 1) {
          cs += FormatColorOp(stops.front().color, false, usedAlphas);
          cs += BuildRoundedRectPath(lg->bounds, lg->radius, false);
          cs += "f\n";
        } else {
          const float vx = lg->endPoint.x - lg->startPoint.x;
          const float vy = lg->endPoint.y - lg->startPoint.y;
          const bool vertical =
              (vx * vx + vy * vy) > 1e-6f && std::fabs(vy) >= std::fabs(vx);
          const bool reverseDir = vertical ? (vy < 0.0f) : (vx < 0.0f);
          const int bands = 12;

          for (int band = 0; band < bands; ++band) {
            float t0 = static_cast<float>(band) / static_cast<float>(bands);
            float t1 = static_cast<float>(band + 1) / static_cast<float>(bands);
            float tm = 0.5f * (t0 + t1);
            if (reverseDir) tm = 1.0f - tm;
            ColorF c = SampleGradientStops(stops, tm);
            if (c.a <= 0.001f) continue;
            float tStart = reverseDir ? (1.0f - t1) : t0;
            float tEnd = reverseDir ? (1.0f - t0) : t1;
            cs += FormatColorOp(c, false, usedAlphas);
            if (vertical) {
              float y = lg->bounds.y + tStart * lg->bounds.height;
              float h = (tEnd - tStart) * lg->bounds.height;
              if (band > 0) {
                y -= 0.35f;
                h += 0.35f;
              }
              if (band + 1 < bands) h += 0.35f;
              cs += FormatNum(lg->bounds.x) + " " + FormatNum(y) + " " +
                    FormatNum(lg->bounds.width) + " " + FormatNum(h) +
                    " re f\n";
            } else {
              float x = lg->bounds.x + tStart * lg->bounds.width;
              float w = (tEnd - tStart) * lg->bounds.width;
              if (band > 0) {
                x -= 0.35f;
                w += 0.35f;
              }
              if (band + 1 < bands) w += 0.35f;
              cs += FormatNum(x) + " " + FormatNum(lg->bounds.y) + " " +
                    FormatNum(w) + " " + FormatNum(lg->bounds.height) +
                    " re f\n";
            }
          }
        }
        cs += "Q\n";
        continue;
      }

      if (const auto* rg = std::get_if<RadialGradientItem>(&item)) {
        if (rg->bounds.isEmpty()) continue;
        std::vector<GradientStop> stops = NormalizeStops(rg->stops);
        if (stops.empty()) continue;
        cs += "q\n";
        cs += BuildRoundedRectPath(rg->bounds, rg->borderRadius, false);
        cs += "W n\n";
        const float rx =
            IsFinitePos(rg->radiusXY.width) ? rg->radiusXY.width : 0.5f;
        const float ry =
            IsFinitePos(rg->radiusXY.height) ? rg->radiusXY.height : 0.5f;
        const float cx =
            rg->bounds.x + (std::isfinite(rg->center.x) ? rg->center.x : 0.0f);
        const float cy =
            rg->bounds.y + (std::isfinite(rg->center.y) ? rg->center.y : 0.0f);
        if (stops.size() == 1) {
          cs += FormatColorOp(stops.front().color, false, usedAlphas);
          cs += BuildRoundedRectPath(rg->bounds, rg->borderRadius, false);
          cs += "f\n";
        } else {
          const int rings = 12;
          for (int i = rings - 1; i >= 0; --i) {
            float t = (static_cast<float>(i) + 0.5f) /
                      static_cast<float>(rings);
            ColorF c = SampleGradientStops(stops, t);
            if (c.a <= 0.001f) continue;
            float frac = (static_cast<float>(i) + 1.0f) /
                         static_cast<float>(rings);
            cs += FormatColorOp(c, false, usedAlphas);
            cs += BuildEllipsePath(cx, cy, rx * frac, ry * frac);
            cs += "f\n";
          }
        }
        cs += "Q\n";
        continue;
      }

      if (const auto* tx = std::get_if<TextItem>(&item)) {
        if (tx->text.empty() || Clamp01(tx->color.a) <= 0.0f) continue;
        float fontSize =
            (std::isfinite(tx->fontSize) && tx->fontSize >= 1.0f)
                ? std::min(tx->fontSize, 400.0f)
                : 16.0f;
        bool bold = tx->fontWeight >= 600.0f;
        const char* fontRes = bold ? "/F2" : "/F1";

        float x = tx->origin.x;
        float baselineY = tx->origin.y + fontSize * 0.85f;
        std::string escaped = EscapePdfString(tx->text);
        if (escaped.empty()) continue;

        cs += "q\n";
        cs += FormatColorOp(tx->color, false, usedAlphas);
        cs += "BT\n";
        cs += std::string(fontRes) + " " + FormatNum(fontSize) + " Tf\n";
        cs += FormatNum(x) + " " + FormatNum(baselineY) + " Td\n";
        cs += "(" + escaped + ") Tj\n";
        cs += "ET\n";

        if (tx->underline || tx->lineThrough) {
          float approxW = tx->bounds.width;
          if (!IsFinitePos(approxW)) {
            approxW =
                static_cast<float>(tx->text.size()) * fontSize * 0.55f;
          }
          float thickness = std::max(0.6f, fontSize * 0.07f);
          cs += FormatColorOp(tx->color, true, usedAlphas);
          cs += FormatNum(thickness) + " w\n";
          if (tx->underline) {
            float uy = baselineY + fontSize * 0.12f;
            cs += FormatNum(x) + " " + FormatNum(uy) + " m " +
                  FormatNum(x + approxW) + " " + FormatNum(uy) + " l S\n";
          }
          if (tx->lineThrough) {
            float ly = baselineY - fontSize * 0.28f;
            cs += FormatNum(x) + " " + FormatNum(ly) + " m " +
                  FormatNum(x + approxW) + " " + FormatNum(ly) + " l S\n";
          }
        }
        cs += "Q\n";
        continue;
      }

      if (const auto* img = std::get_if<ImageItem>(&item)) {
        if (img->bounds.isEmpty()) continue;
        auto it = imageIndexMap.find(img->imageKey.id);
        if (it == imageIndexMap.end()) continue;
        float opacity = Clamp01(img->opacity);
        if (opacity <= 0.0f) continue;

        cs += "q\n";
        if (opacity < 0.999f) {
          int key = AlphaKey(opacity);
          usedAlphas.insert(key);
          cs += "/GS" + std::to_string(key) + " gs\n";
        }
        if (!img->radius.isZero()) {
          cs += BuildRoundedRectPath(img->bounds, img->radius, false);
          cs += "W n\n";
        }
        // Под Y-инвертированной матрицей переворачиваем изображение по вертикали,
        // чтобы первая строка растра (верх) осталась сверху.
        cs += FormatNum(img->bounds.width) + " 0 0 " +
              FormatNum(-img->bounds.height) + " " + FormatNum(img->bounds.x) +
              " " + FormatNum(img->bounds.bottom()) + " cm\n";
        cs += imageNames[it->second] + " Do\n";
        cs += "Q\n";
        continue;
      }

      if (const auto* cl = std::get_if<PushClipItem>(&item)) {
        if (cl->clipRect.isEmpty()) continue;
        cs += "q\n";
        cs += BuildRoundedRectPath(cl->clipRect, cl->radius, false);
        cs += "W n\n";
        frameStack.push_back(FrameKind::Clip);
        continue;
      }

      if (std::holds_alternative<PopClipItem>(item)) {
        if (!frameStack.empty() && frameStack.back() == FrameKind::Clip) {
          cs += "Q\n";
          frameStack.pop_back();
        }
        continue;
      }

      if (const auto* sc = std::get_if<PushStackingContextItem>(&item)) {
        cs += "q\n";
        float effOpacity = Clamp01(sc->opacity);
        for (const auto& fop : sc->filters) {
          if (!std::isfinite(fop.amount) || fop.amount <= 0.0f) continue;
          if (fop.kind == FilterKind::Opacity) {
            effOpacity *= Clamp01(fop.amount);
          } else if (fop.kind == FilterKind::Grayscale ||
                     fop.kind == FilterKind::Sepia) {
            effOpacity *= std::max(0.0f, 1.0f - 0.25f * Clamp01(fop.amount));
          }
        }
        if (effOpacity < 0.999f) {
          int key = AlphaKey(effOpacity);
          usedAlphas.insert(key);
          cs += "/GS" + std::to_string(key) + " gs\n";
        }
        float tx = sc->transform.m[3] - sc->scrollOffset.x;
        float tyOff = sc->transform.m[7] - sc->scrollOffset.y;
        float a = sc->transform.m[0];
        float c = sc->transform.m[1];
        float b = sc->transform.m[4];
        float d = sc->transform.m[5];
        if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c) ||
            !std::isfinite(d) || !std::isfinite(tx) || !std::isfinite(tyOff)) {
          a = 1.0f;
          b = 0.0f;
          c = 0.0f;
          d = 1.0f;
          tx = 0.0f;
          tyOff = 0.0f;
        }
        bool nonIdentity = std::fabs(a - 1.0f) > 1e-4f ||
                           std::fabs(b) > 1e-4f || std::fabs(c) > 1e-4f ||
                           std::fabs(d - 1.0f) > 1e-4f ||
                           std::fabs(tx) > 1e-3f || std::fabs(tyOff) > 1e-3f;
        if (nonIdentity) {
          cs += FormatNum(a, 4) + " " + FormatNum(b, 4) + " " +
                FormatNum(c, 4) + " " + FormatNum(d, 4) + " " +
                FormatNum(tx, 3) + " " + FormatNum(tyOff, 3) + " cm\n";
        }
        frameStack.push_back(FrameKind::Stacking);
        continue;
      }

      if (std::holds_alternative<PopStackingContextItem>(item)) {
        if (!frameStack.empty() && frameStack.back() == FrameKind::Stacking) {
          cs += "Q\n";
          frameStack.pop_back();
        }
        continue;
      }
    }

    // Закрываем все оставшиеся открытые состояния q для идеального баланса.
    while (!frameStack.empty()) {
      cs += "Q\n";
      frameStack.pop_back();
    }
    cs += "Q\n";

    pageObjects.push_back(EncodeStream(cs, opts.compressStreams));
  }

  // Распределение косвенных объектов:
  // 1 = Catalog, 2 = Info, 3 = Pages, 4 = F1, 5 = F2,
  // затем ExtGState, затем Image XObject, затем Page, затем Content Stream.
  const int nextObj = 6;
  const int gsBase = nextObj;
  std::map<int, int> gsObjMap;
  int cursor = gsBase;
  for (int key : usedAlphas) {
    gsObjMap[key] = cursor++;
  }
  const int imageBase = cursor;
  cursor += static_cast<int>(imageObjects.size());
  const int pageBase = cursor;
  cursor += static_cast<int>(pageCount);
  const int contentBase = cursor;
  cursor += static_cast<int>(pageCount);
  const int totalObjects = cursor - 1;

  // Сборка PDF-документа.
  PdfWriter w;
  static constexpr char kHeader[] = "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n";
  w.AppendRaw(kHeader, sizeof(kHeader) - 1);

  std::vector<size_t> offsets;
  offsets.reserve(static_cast<size_t>(totalObjects) + 1);

  auto beginObj = [&](int num) {
    offsets.push_back(w.data.size());
    w.Append(std::to_string(num) + " 0 obj\n");
  };

  // 1: /Catalog
  beginObj(1);
  w.Append("<< /Type /Catalog /Pages 3 0 R >>\nendobj\n");

  // 2: /Info
  beginObj(2);
  w.Append("<< /Title (" + EscapePdfMetadata(opts.title) + ")\n");
  w.Append("   /Creator (" + EscapePdfMetadata(opts.creator) + ")\n");
  w.Append("   /Producer (Firefox-CPP WebRender PDF 1.4) >>\nendobj\n");

  // 3: /Pages
  beginObj(3);
  {
    std::string kids = "[";
    for (size_t i = 0; i < pageCount; ++i) {
      if (i > 0) kids += " ";
      kids += std::to_string(pageBase + static_cast<int>(i)) + " 0 R";
    }
    kids += "]";
    w.Append("<< /Type /Pages /Kids " + kids + " /Count " +
             std::to_string(pageCount) + " >>\nendobj\n");
  }

  // 4: /F1 Helvetica
  beginObj(4);
  w.Append(
      "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica "
      "/Encoding /WinAnsiEncoding >>\nendobj\n");

  // 5: /F2 Helvetica-Bold
  beginObj(5);
  w.Append(
      "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold "
      "/Encoding /WinAnsiEncoding >>\nendobj\n");

  // ExtGState для полупрозрачных элементов
  for (const auto& [key, objNum] : gsObjMap) {
    beginObj(objNum);
    float alpha = static_cast<float>(key) / 1000.0f;
    w.Append("<< /Type /ExtGState /ca " + FormatNum(alpha, 3) + " /CA " +
             FormatNum(alpha, 3) + " >>\nendobj\n");
  }

  // Изображения XObject
  for (size_t i = 0; i < imageObjects.size(); ++i) {
    const int imgW = imageDimensions[i].first;
    const int imgH = imageDimensions[i].second;
    const auto& es = imageObjects[i];
    beginObj(imageBase + static_cast<int>(i));
    w.Append("<< /Type /XObject /Subtype /Image\n");
    w.Append("   /Width " + std::to_string(imgW) + " /Height " +
             std::to_string(imgH) + "\n");
    w.Append("   /ColorSpace /DeviceRGB /BitsPerComponent 8");
    if (es.compressed) w.Append(" /Filter /FlateDecode");
    w.Append(" /Length " + std::to_string(es.bytes.size()) + " >>\nstream\n");
    w.AppendBytes(es.bytes);
    w.Append("\nendstream\nendobj\n");
  }

  // Страницы
  for (size_t i = 0; i < pageCount; ++i) {
    const int pageObjNum = pageBase + static_cast<int>(i);
    const int contentObjNum = contentBase + static_cast<int>(i);
    beginObj(pageObjNum);
    std::string resDict =
        "<< /ProcSet [/PDF /Text /ImageC] /Font << /F1 4 0 R /F2 5 0 R >>";
    if (!gsObjMap.empty()) {
      resDict += " /ExtGState << ";
      bool first = true;
      for (const auto& [key, objNum] : gsObjMap) {
        if (!first) resDict += " ";
        first = false;
        resDict += "/GS" + std::to_string(key) + " " +
                   std::to_string(objNum) + " 0 R";
      }
      resDict += " >>";
    }
    if (!imageNames.empty()) {
      resDict += " /XObject << ";
      for (size_t j = 0; j < imageNames.size(); ++j) {
        if (j > 0) resDict += " ";
        resDict += imageNames[j] + " " +
                   std::to_string(imageBase + static_cast<int>(j)) + " 0 R";
      }
      resDict += " >>";
    }
    resDict += " >>";
    w.Append("<< /Type /Page /Parent 3 0 R /MediaBox [0 0 " +
             FormatNum(pageW) + " " + FormatNum(pageH) + "]\n");
    w.Append("   /Resources " + resDict + "\n");
    w.Append("   /Contents " + std::to_string(contentObjNum) +
             " 0 R >>\nendobj\n");
  }

  // Контентные потоки страниц
  for (size_t i = 0; i < pageCount; ++i) {
    const int contentObjNum = contentBase + static_cast<int>(i);
    const auto& es = pageObjects[i];
    beginObj(contentObjNum);
    w.Append("<< /Length " + std::to_string(es.bytes.size()));
    if (es.compressed) w.Append(" /Filter /FlateDecode");
    w.Append(" >>\nstream\n");
    w.AppendBytes(es.bytes);
    w.Append("\nendstream\nendobj\n");
  }

  // Таблица xref (точные 10-значные смещения `%010zu 00000 n \n`)
  const size_t xrefOffset = w.data.size();
  const int xrefCount = totalObjects + 1;
  w.Append("xref\n0 " + std::to_string(xrefCount) + "\n");
  w.Append("0000000000 65535 f \n");
  for (size_t off : offsets) {
    char line[32];
    std::snprintf(line, sizeof(line), "%010zu 00000 n \n", off);
    w.Append(line);
  }

  w.Append("trailer\n<< /Size " + std::to_string(xrefCount) +
           " /Root 1 0 R /Info 2 0 R >>\n");
  w.Append("startxref\n" + std::to_string(xrefOffset) + "\n%%EOF\n");

  result.ok = true;
  result.pageCount = pageCount;
  result.bytes = std::move(w.data);
  result.error.clear();
  return result;
}

bool ExportDisplayListToPdfFile(const std::string& path,
                                const BuiltDisplayList& dl,
                                const ResourceStore& resources,
                                const PdfPageOptions& opts,
                                size_t* outPageCount) {
  PdfExportResult res = ExportDisplayListToPdf(dl, resources, opts);
  if (!res.ok) return false;
  if (!WriteFileAtomic(path, res.bytes)) return false;
  if (outPageCount) *outPageCount = res.pageCount;
  return true;
}

}  // namespace webrender::pdf

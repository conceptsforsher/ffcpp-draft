/* MPL 2.0 - style/color
 *
 * Реализация таблицы 148 именованных цветов CSS Color 4, конвертеров
 * пространств (sRGB, HSL, HWB, Lab, Oklab, Oklch) и color-mix().
 */
#include "style/color/convert.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>

#include "style/cssparser/tokenizer.hpp"

namespace style::color {

namespace {

constexpr float kPi = 3.14159265358979323846f;

std::string ToLowerTrim(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
    s.remove_prefix(1);
  }
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
    s.remove_suffix(1);
  }
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

int HexDigit(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::optional<float> ParseNumberOrPct(std::string_view tok,
                                      float pctScale) noexcept {
  std::string s = ToLowerTrim(tok);
  if (s.empty()) return std::nullopt;
  bool isPct = (!s.empty() && s.back() == '%');
  if (isPct) s.pop_back();
  char* endp = nullptr;
  float v = std::strtof(s.c_str(), &endp);
  if (!endp || *endp != '\0') return std::nullopt;
  return isPct ? (v * pctScale / 100.0f) : v;
}

std::optional<float> ParseAngleDeg(std::string_view tok) noexcept {
  std::string s = ToLowerTrim(tok);
  if (s.empty()) return std::nullopt;
  char* endp = nullptr;
  float v = std::strtof(s.c_str(), &endp);
  if (!endp || endp == s.c_str()) return std::nullopt;
  std::string_view unit(endp);
  if (unit.empty() || unit == "deg") return v;
  if (unit == "rad") return v * (180.0f / kPi);
  if (unit == "grad") return v * 0.9f;
  if (unit == "turn") return v * 360.0f;
  return std::nullopt;
}

// Разбиение аргументов CSS-функции (поддерживает и запятые, и пробелы + '/').
std::vector<std::string> SplitColorArgs(std::string_view inner,
                                        std::string& outAlpha) {
  outAlpha.clear();
  std::string body(inner);
  size_t slash = body.find('/');
  if (slash != std::string::npos) {
    outAlpha = ToLowerTrim(std::string_view(body).substr(slash + 1));
    body = body.substr(0, slash);
  }
  std::vector<std::string> res;
  if (body.find(',') != std::string::npos) {
    for (const auto& p : cssparser::SplitTopLevel(body, ',')) {
      std::string t = ToLowerTrim(p);
      if (!t.empty()) res.push_back(std::move(t));
    }
    if (res.size() == 4 && outAlpha.empty()) {
      outAlpha = res[3];
      res.pop_back();
    }
  } else {
    size_t i = 0;
    while (i < body.size()) {
      while (i < body.size() && std::isspace(static_cast<unsigned char>(body[i]))) ++i;
      if (i >= body.size()) break;
      size_t start = i;
      int depth = 0;
      while (i < body.size()) {
        if (body[i] == '(') ++depth;
        else if (body[i] == ')' && depth > 0) --depth;
        else if (depth == 0 && std::isspace(static_cast<unsigned char>(body[i]))) break;
        ++i;
      }
      res.push_back(ToLowerTrim(std::string_view(body).substr(start, i - start)));
    }
  }
  return res;
}

}  // namespace

// Полная таблица 148 именованных цветов CSS Color 4.
std::optional<RGBAColor> lookup_named_color(std::string_view name) {
  static const std::unordered_map<std::string, uint32_t> kNamed = {
      {"aliceblue", 0xF0F8FF}, {"antiquewhite", 0xFAEBD7}, {"aqua", 0x00FFFF},
      {"aquamarine", 0x7FFFD4}, {"azure", 0xF0FFFF}, {"beige", 0xF5F5DC},
      {"bisque", 0xFFE4C4}, {"black", 0x000000}, {"blanchedalmond", 0xFFEBCD},
      {"blue", 0x0000FF}, {"blueviolet", 0x8A2BE2}, {"brown", 0xA52A2A},
      {"burlywood", 0xDEB887}, {"cadetblue", 0x5F9EA0}, {"chartreuse", 0x7FFF00},
      {"chocolate", 0xD2691E}, {"coral", 0xFF7F50}, {"cornflowerblue", 0x6495ED},
      {"cornsilk", 0xFFF8DC}, {"crimson", 0xDC143C}, {"cyan", 0x00FFFF},
      {"darkblue", 0x00008B}, {"darkcyan", 0x008B8B}, {"darkgoldenrod", 0xB8860B},
      {"darkgray", 0xA9A9A9}, {"darkgreen", 0x006400}, {"darkgrey", 0xA9A9A9},
      {"darkkhaki", 0xBDB76B}, {"darkmagenta", 0x8B008B}, {"darkolivegreen", 0x556B2F},
      {"darkorange", 0xFF8C00}, {"darkorchid", 0x9932CC}, {"darkred", 0x8B0000},
      {"darksalmon", 0xE9967A}, {"darkseagreen", 0x8FBC8F}, {"darkslateblue", 0x483D8B},
      {"darkslategray", 0x2F4F4F}, {"darkslategrey", 0x2F4F4F}, {"darkturquoise", 0x00CED1},
      {"darkviolet", 0x9400D3}, {"deeppink", 0xFF1493}, {"deepskyblue", 0x00BFFF},
      {"dimgray", 0x696969}, {"dimgrey", 0x696969}, {"dodgerblue", 0x1E90FF},
      {"firebrick", 0xB22222}, {"floralwhite", 0xFFFAF0}, {"forestgreen", 0x228B22},
      {"fuchsia", 0xFF00FF}, {"gainsboro", 0xDCDCDC}, {"ghostwhite", 0xF8F8FF},
      {"gold", 0xFFD700}, {"goldenrod", 0xDAA520}, {"gray", 0x808080},
      {"green", 0x008000}, {"greenyellow", 0xADFF2F}, {"grey", 0x808080},
      {"honeydew", 0xF0FFF0}, {"hotpink", 0xFF69B4}, {"indianred", 0xCD5C5C},
      {"indigo", 0x4B0082}, {"ivory", 0xFFFFF0}, {"khaki", 0xF0E68C},
      {"lavender", 0xE6E6FA}, {"lavenderblush", 0xFFF0F5}, {"lawngreen", 0x7CFC00},
      {"lemonchiffon", 0xFFFACD}, {"lightblue", 0xADD8E6}, {"lightcoral", 0xF08080},
      {"lightcyan", 0xE0FFFF}, {"lightgoldenrodyellow", 0xFAFAD2}, {"lightgray", 0xD3D3D3},
      {"lightgreen", 0x90EE90}, {"lightgrey", 0xD3D3D3}, {"lightpink", 0xFFB6C1},
      {"lightsalmon", 0xFFA07A}, {"lightseagreen", 0x20B2AA}, {"lightskyblue", 0x87CEFA},
      {"lightslategray", 0x778899}, {"lightslategrey", 0x778899}, {"lightsteelblue", 0xB0C4DE},
      {"lightyellow", 0xFFFFE0}, {"lime", 0x00FF00}, {"limegreen", 0x32CD32},
      {"linen", 0xFAF0E6}, {"magenta", 0xFF00FF}, {"maroon", 0x800000},
      {"mediumaquamarine", 0x66CDAA}, {"mediumblue", 0x0000CD}, {"mediumorchid", 0xBA55D3},
      {"mediumpurple", 0x9370DB}, {"mediumseagreen", 0x3CB371}, {"mediumslateblue", 0x7B68EE},
      {"mediumspringgreen", 0x00FA9A}, {"mediumturquoise", 0x48D1CC}, {"mediumvioletred", 0xC71585},
      {"midnightblue", 0x191970}, {"mintcream", 0xF5FFFA}, {"mistyrose", 0xFFE4E1},
      {"moccasin", 0xFFE4B5}, {"navajowhite", 0xFFDEAD}, {"navy", 0x000080},
      {"oldlace", 0xFDF5E6}, {"olive", 0x808000}, {"olivedrab", 0x6B8E23},
      {"orange", 0xFFA500}, {"orangered", 0xFF4500}, {"orchid", 0xDA70D6},
      {"palegoldenrod", 0xEEE8AA}, {"palegreen", 0x98FB98}, {"paleturquoise", 0xAFEEEE},
      {"palevioletred", 0xDB7093}, {"papayawhip", 0xFFEFD5}, {"peachpuff", 0xFFDAB9},
      {"peru", 0xCD853F}, {"pink", 0xFFC0CB}, {"plum", 0xDDA0DD},
      {"powderblue", 0xB0E0E6}, {"purple", 0x800080}, {"rebeccapurple", 0x663399},
      {"red", 0xFF0000}, {"rosybrown", 0xBC8F8F}, {"royalblue", 0x4169E1},
      {"saddlebrown", 0x8B4513}, {"salmon", 0xFA8072}, {"sandybrown", 0xF4A460},
      {"seagreen", 0x2E8B57}, {"seashell", 0xFFF5EE}, {"sienna", 0xA0522D},
      {"silver", 0xC0C0C0}, {"skyblue", 0x87CEEB}, {"slateblue", 0x6A5ACD},
      {"slategray", 0x708090}, {"slategrey", 0x708090}, {"snow", 0xFFFAFA},
      {"springgreen", 0x00FF7F}, {"steelblue", 0x4682B4}, {"tan", 0xD2B48C},
      {"teal", 0x008080}, {"thistle", 0xD8BFD8}, {"tomato", 0xFF6347},
      {"turquoise", 0x40E0D0}, {"violet", 0xEE82EE}, {"wheat", 0xF5DEB3},
      {"white", 0xFFFFFF}, {"whitesmoke", 0xF5F5F5}, {"yellow", 0xFFFF00},
      {"yellowgreen", 0x9ACD32},
  };

  std::string key = ToLowerTrim(name);
  if (key == "transparent") {
    return RGBAColor::transparent();
  }
  auto it = kNamed.find(key);
  if (it == kNamed.end()) return std::nullopt;
  uint32_t rgb = it->second;
  return RGBAColor::from_u8(static_cast<uint8_t>((rgb >> 16) & 0xFF),
                            static_cast<uint8_t>((rgb >> 8) & 0xFF),
                            static_cast<uint8_t>(rgb & 0xFF));
}

float srgb_to_linear(float c) noexcept {
  float sign = (c < 0.0f) ? -1.0f : 1.0f;
  float absC = std::fabs(c);
  if (absC <= 0.04045f) {
    return c / 12.92f;
  }
  return sign * std::pow((absC + 0.055f) / 1.055f, 2.4f);
}

float linear_to_srgb(float c) noexcept {
  float sign = (c < 0.0f) ? -1.0f : 1.0f;
  float absC = std::fabs(c);
  if (absC <= 0.0031308f) {
    return c * 12.92f;
  }
  return sign * (1.055f * std::pow(absC, 1.0f / 2.4f) - 0.055f);
}

HSLColor rgb_to_hsl(float r, float g, float b, float a) noexcept {
  float maxC = std::max({r, g, b});
  float minC = std::min({r, g, b});
  float l = (maxC + minC) * 0.5f;
  float d = maxC - minC;
  float h = 0.0f;
  float s = 0.0f;
  if (d > 1e-6f) {
    s = d / (1.0f - std::fabs(2.0f * l - 1.0f));
    if (maxC == r) {
      h = 60.0f * std::fmod(((g - b) / d), 6.0f);
    } else if (maxC == g) {
      h = 60.0f * (((b - r) / d) + 2.0f);
    } else {
      h = 60.0f * (((r - g) / d) + 4.0f);
    }
    if (h < 0.0f) h += 360.0f;
  }
  return {h, s, l, a};
}

RGBAColor hsl_to_rgb(float h, float s, float l, float a) noexcept {
  h = std::fmod(h, 360.0f);
  if (h < 0.0f) h += 360.0f;
  s = std::clamp(s, 0.0f, 1.0f);
  l = std::clamp(l, 0.0f, 1.0f);
  float c = (1.0f - std::fabs(2.0f * l - 1.0f)) * s;
  float x = c * (1.0f - std::fabs(std::fmod(h / 60.0f, 2.0f) - 1.0f));
  float m = l - c * 0.5f;
  float r = 0, g = 0, b = 0;
  if (h < 60.0f) { r = c; g = x; }
  else if (h < 120.0f) { r = x; g = c; }
  else if (h < 180.0f) { g = c; b = x; }
  else if (h < 240.0f) { g = x; b = c; }
  else if (h < 300.0f) { r = x; b = c; }
  else { r = c; b = x; }
  return {r + m, g + m, b + m, std::clamp(a, 0.0f, 1.0f)};
}

RGBAColor hwb_to_rgb(float h, float w, float b, float a) noexcept {
  if (w + b >= 1.0f) {
    float gray = w / (w + b);
    return {gray, gray, gray, std::clamp(a, 0.0f, 1.0f)};
  }
  RGBAColor rgb = hsl_to_rgb(h, 1.0f, 0.5f, a);
  float scale = 1.0f - w - b;
  return {rgb.red * scale + w, rgb.green * scale + w, rgb.blue * scale + w,
          rgb.alpha};
}

OklabColor rgb_to_oklab(const RGBAColor& c) noexcept {
  // Матрицы Björn Ottosson / CSS Color Level 4 §10.2.
  float r = srgb_to_linear(c.red);
  float g = srgb_to_linear(c.green);
  float b = srgb_to_linear(c.blue);

  float l = std::cbrtf(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
  float m = std::cbrtf(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
  float s = std::cbrtf(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);

  return {
      0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s,
      1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
      0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s,
      c.alpha,
  };
}

RGBAColor oklab_to_rgb(const OklabColor& c) noexcept {
  float l_ = c.l + 0.3963377774f * c.a + 0.2158037573f * c.b;
  float m_ = c.l - 0.1055613458f * c.a - 0.0638541728f * c.b;
  float s_ = c.l - 0.0894841775f * c.a - 1.2914855480f * c.b;

  float l = l_ * l_ * l_;
  float m = m_ * m_ * m_;
  float s = s_ * s_ * s_;

  float r = +4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s;
  float g = -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s;
  float b = -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s;

  return {
      std::clamp(linear_to_srgb(r), 0.0f, 1.0f),
      std::clamp(linear_to_srgb(g), 0.0f, 1.0f),
      std::clamp(linear_to_srgb(b), 0.0f, 1.0f),
      std::clamp(c.alpha, 0.0f, 1.0f),
  };
}

OklchColor oklab_to_oklch(const OklabColor& c) noexcept {
  float chroma = std::sqrt(c.a * c.a + c.b * c.b);
  float hue = std::atan2(c.b, c.a) * (180.0f / kPi);
  if (hue < 0.0f) hue += 360.0f;
  return {c.l, chroma, hue, c.alpha};
}

OklabColor oklch_to_oklab(const OklchColor& c) noexcept {
  float rad = c.h * (kPi / 180.0f);
  return {c.l, c.c * std::cos(rad), c.c * std::sin(rad), c.alpha};
}

LabColor rgb_to_lab(const RGBAColor& c) noexcept {
  float r = srgb_to_linear(c.red);
  float g = srgb_to_linear(c.green);
  float b = srgb_to_linear(c.blue);
  // Linear sRGB -> XYZ D65 -> XYZ D50 (Bradford).
  float x = (0.4360747f * r + 0.3850649f * g + 0.1430804f * b) / 0.96422f;
  float y = (0.2225045f * r + 0.7168786f * g + 0.0606169f * b) / 1.00000f;
  float z = (0.0139322f * r + 0.0971045f * g + 0.7141733f * b) / 0.82521f;

  auto f = [](float t) {
    return (t > 216.0f / 24389.0f) ? std::cbrtf(t)
                                   : ((24389.0f / 27.0f) * t + 16.0f) / 116.0f;
  };
  float fx = f(x), fy = f(y), fz = f(z);
  return {116.0f * fy - 16.0f, 500.0f * (fx - fy), 200.0f * (fy - fz), c.alpha};
}

RGBAColor lab_to_rgb(const LabColor& c) noexcept {
  float fy = (c.l + 16.0f) / 116.0f;
  float fx = fy + c.a / 500.0f;
  float fz = fy - c.b / 200.0f;
  auto invF = [](float t) {
    float t3 = t * t * t;
    return (t3 > 216.0f / 24389.0f) ? t3
                                    : (116.0f * t - 16.0f) / (24389.0f / 27.0f);
  };
  float x = invF(fx) * 0.96422f;
  float y = invF(fy) * 1.00000f;
  float z = invF(fz) * 0.82521f;

  float r = +3.1338561f * x - 1.6168667f * y - 0.4906146f * z;
  float g = -0.9787684f * x + 1.9161415f * y + 0.0334540f * z;
  float b = +0.0719453f * x - 0.2289914f * y + 1.4052427f * z;
  return {
      std::clamp(linear_to_srgb(r), 0.0f, 1.0f),
      std::clamp(linear_to_srgb(g), 0.0f, 1.0f),
      std::clamp(linear_to_srgb(b), 0.0f, 1.0f),
      std::clamp(c.alpha, 0.0f, 1.0f),
  };
}

RGBAColor mix_colors(const RGBAColor& c1, float w1, const RGBAColor& c2,
                     float w2, ColorSpace space) noexcept {
  float sum = w1 + w2;
  if (sum <= 0.0f) return RGBAColor::transparent();
  float p1 = w1 / sum;
  float p2 = w2 / sum;
  float alphaMult = (sum < 1.0f) ? sum : 1.0f;
  float outA = (c1.alpha * p1 + c2.alpha * p2) * alphaMult;

  if (space == ColorSpace::Srgb) {
    return {
        std::clamp(c1.red * p1 + c2.red * p2, 0.0f, 1.0f),
        std::clamp(c1.green * p1 + c2.green * p2, 0.0f, 1.0f),
        std::clamp(c1.blue * p1 + c2.blue * p2, 0.0f, 1.0f),
        std::clamp(outA, 0.0f, 1.0f),
    };
  }
  if (space == ColorSpace::SrgbLinear) {
    float r = srgb_to_linear(c1.red) * p1 + srgb_to_linear(c2.red) * p2;
    float g = srgb_to_linear(c1.green) * p1 + srgb_to_linear(c2.green) * p2;
    float b = srgb_to_linear(c1.blue) * p1 + srgb_to_linear(c2.blue) * p2;
    return {std::clamp(linear_to_srgb(r), 0.0f, 1.0f),
            std::clamp(linear_to_srgb(g), 0.0f, 1.0f),
            std::clamp(linear_to_srgb(b), 0.0f, 1.0f),
            std::clamp(outA, 0.0f, 1.0f)};
  }
  // По умолчанию Oklab (CSS Color 5).
  OklabColor o1 = rgb_to_oklab(c1);
  OklabColor o2 = rgb_to_oklab(c2);
  OklabColor mixed{
      o1.l * p1 + o2.l * p2,
      o1.a * p1 + o2.a * p2,
      o1.b * p1 + o2.b * p2,
      outA,
  };
  return oklab_to_rgb(mixed);
}

std::optional<RGBAColor> parse_css_color(std::string_view input) {
  std::string s = ToLowerTrim(input);
  if (s.empty()) return std::nullopt;

  // 1. Hex-цвета (#rgb, #rgba, #rrggbb, #rrggbbaa).
  if (s[0] == '#') {
    std::string_view h(s.data() + 1, s.size() - 1);
    if (h.size() == 3 || h.size() == 4) {
      int r = HexDigit(h[0]), g = HexDigit(h[1]), b = HexDigit(h[2]);
      int a = (h.size() == 4) ? HexDigit(h[3]) : 15;
      if (r < 0 || g < 0 || b < 0 || a < 0) return std::nullopt;
      return RGBAColor::from_u8(static_cast<uint8_t>(r * 17),
                                static_cast<uint8_t>(g * 17),
                                static_cast<uint8_t>(b * 17),
                                static_cast<uint8_t>(a * 17));
    }
    if (h.size() == 6 || h.size() == 8) {
      auto byteAt = [&](size_t idx) -> int {
        int hi = HexDigit(h[idx]), lo = HexDigit(h[idx + 1]);
        return (hi < 0 || lo < 0) ? -1 : (hi * 16 + lo);
      };
      int r = byteAt(0), g = byteAt(2), b = byteAt(4);
      int a = (h.size() == 8) ? byteAt(6) : 255;
      if (r < 0 || g < 0 || b < 0 || a < 0) return std::nullopt;
      return RGBAColor::from_u8(static_cast<uint8_t>(r),
                                static_cast<uint8_t>(g),
                                static_cast<uint8_t>(b),
                                static_cast<uint8_t>(a));
    }
    return std::nullopt;
  }

  // 2. Именованный цвет.
  if (auto named = lookup_named_color(s)) {
    return named;
  }

  // 3. Функциональная запись: fn(...).
  size_t lp = s.find('(');
  if (lp == std::string::npos || s.back() != ')') return std::nullopt;
  std::string_view fn(s.data(), lp);
  std::string_view inner(s.data() + lp + 1, s.size() - lp - 2);

  if (fn == "rgb" || fn == "rgba") {
    std::string alphaStr;
    auto args = SplitColorArgs(inner, alphaStr);
    if (args.size() != 3) return std::nullopt;
    auto r = ParseNumberOrPct(args[0], 255.0f);
    auto g = ParseNumberOrPct(args[1], 255.0f);
    auto b = ParseNumberOrPct(args[2], 255.0f);
    if (!r || !g || !b) return std::nullopt;
    float a = 1.0f;
    if (!alphaStr.empty()) {
      auto pa = ParseNumberOrPct(alphaStr, 1.0f);
      if (!pa) return std::nullopt;
      a = std::clamp(*pa, 0.0f, 1.0f);
    }
    return RGBAColor{std::clamp(*r / 255.0f, 0.0f, 1.0f),
                     std::clamp(*g / 255.0f, 0.0f, 1.0f),
                     std::clamp(*b / 255.0f, 0.0f, 1.0f), a};
  }

  if (fn == "hsl" || fn == "hsla") {
    std::string alphaStr;
    auto args = SplitColorArgs(inner, alphaStr);
    if (args.size() != 3) return std::nullopt;
    auto h = ParseAngleDeg(args[0]);
    auto sat = ParseNumberOrPct(args[1], 100.0f);
    auto lig = ParseNumberOrPct(args[2], 100.0f);
    if (!h || !sat || !lig) return std::nullopt;
    float a = 1.0f;
    if (!alphaStr.empty()) {
      auto pa = ParseNumberOrPct(alphaStr, 1.0f);
      if (!pa) return std::nullopt;
      a = std::clamp(*pa, 0.0f, 1.0f);
    }
    return hsl_to_rgb(*h, *sat / 100.0f, *lig / 100.0f, a);
  }

  if (fn == "hwb") {
    std::string alphaStr;
    auto args = SplitColorArgs(inner, alphaStr);
    if (args.size() != 3) return std::nullopt;
    auto h = ParseAngleDeg(args[0]);
    auto w = ParseNumberOrPct(args[1], 100.0f);
    auto b = ParseNumberOrPct(args[2], 100.0f);
    if (!h || !w || !b) return std::nullopt;
    float a = 1.0f;
    if (!alphaStr.empty()) {
      auto pa = ParseNumberOrPct(alphaStr, 1.0f);
      if (!pa) return std::nullopt;
      a = std::clamp(*pa, 0.0f, 1.0f);
    }
    return hwb_to_rgb(*h, *w / 100.0f, *b / 100.0f, a);
  }

  if (fn == "oklab") {
    std::string alphaStr;
    auto args = SplitColorArgs(inner, alphaStr);
    if (args.size() != 3) return std::nullopt;
    auto l = ParseNumberOrPct(args[0], 1.0f);
    auto ca = ParseNumberOrPct(args[1], 0.4f);
    auto cb = ParseNumberOrPct(args[2], 0.4f);
    if (!l || !ca || !cb) return std::nullopt;
    float a = 1.0f;
    if (!alphaStr.empty()) {
      auto pa = ParseNumberOrPct(alphaStr, 1.0f);
      if (!pa) return std::nullopt;
      a = std::clamp(*pa, 0.0f, 1.0f);
    }
    return oklab_to_rgb({*l, *ca, *cb, a});
  }

  if (fn == "oklch") {
    std::string alphaStr;
    auto args = SplitColorArgs(inner, alphaStr);
    if (args.size() != 3) return std::nullopt;
    auto l = ParseNumberOrPct(args[0], 1.0f);
    auto c = ParseNumberOrPct(args[1], 0.4f);
    auto h = ParseAngleDeg(args[2]);
    if (!l || !c || !h) return std::nullopt;
    float a = 1.0f;
    if (!alphaStr.empty()) {
      auto pa = ParseNumberOrPct(alphaStr, 1.0f);
      if (!pa) return std::nullopt;
      a = std::clamp(*pa, 0.0f, 1.0f);
    }
    return oklab_to_rgb(oklch_to_oklab({*l, *c, *h, a}));
  }

  if (fn == "color-mix") {
    auto parts = cssparser::SplitTopLevel(inner, ',');
    if (parts.size() != 3) return std::nullopt;
    std::string mode = ToLowerTrim(parts[0]);
    ColorSpace space = ColorSpace::Oklab;
    if (mode.find("srgb-linear") != std::string::npos) {
      space = ColorSpace::SrgbLinear;
    } else if (mode.find("srgb") != std::string::npos) {
      space = ColorSpace::Srgb;
    }
    auto parseSide = [](std::string_view side, RGBAColor& outCol,
                        std::optional<float>& outPct) -> bool {
      std::string dummy;
      auto toks = SplitColorArgs(side, dummy);
      if (toks.empty() || toks.size() > 2) return false;
      for (const auto& t : toks) {
        if (!t.empty() && t.back() == '%') {
          auto p = ParseNumberOrPct(t, 1.0f);
          if (!p) return false;
          outPct = *p;
        } else {
          auto c = parse_css_color(t);
          if (!c) return false;
          outCol = *c;
        }
      }
      return true;
    };
    RGBAColor c1, c2;
    std::optional<float> p1, p2;
    if (!parseSide(parts[1], c1, p1) || !parseSide(parts[2], c2, p2)) {
      return std::nullopt;
    }
    if (!p1 && !p2) {
      p1 = 0.5f;
      p2 = 0.5f;
    } else if (p1 && !p2) {
      p2 = std::max(0.0f, 1.0f - *p1);
    } else if (!p1 && p2) {
      p1 = std::max(0.0f, 1.0f - *p2);
    }
    return mix_colors(c1, *p1, c2, *p2, space);
  }

  return std::nullopt;
}

}  // namespace style::color

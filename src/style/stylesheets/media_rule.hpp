/* MPL 2.0 - style/stylesheets/media_rule
 *
 * Правило @media и вычислитель Media Queries Level 4
 * (перевод servo/components/style/media_queries/).
 */
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "style/cssparser/tokenizer.hpp"
#include "style/stylesheets/style_rule.hpp"
#include "style/values/specified/length.hpp"

namespace style::stylesheets {

struct MediaEvaluationContext {
  float viewport_width{1280.0f};
  float viewport_height{720.0f};
  float device_pixel_ratio{1.0f};
  float root_font_size{16.0f};
  bool is_print{false};
  bool prefers_dark_mode{false};
  bool prefers_reduced_motion{false};
  bool can_hover{true};
};

class MediaRule {
 public:
  void set_condition(std::string_view cond) { mCondition.assign(cond); }
  const std::string& condition() const noexcept { return mCondition; }

  std::vector<StyleRule>& rules() noexcept { return mRules; }
  const std::vector<StyleRule>& rules() const noexcept { return mRules; }

  bool evaluate(const MediaEvaluationContext& ctx) const {
    if (mCondition.empty()) return true;
    // Запятая в @media означает логическое ИЛИ.
    for (const auto& branch : cssparser::SplitTopLevel(mCondition, ',')) {
      if (EvalSingleQuery(branch, ctx)) return true;
    }
    return false;
  }

 private:
  static std::string TrimLower(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
      s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
      s.remove_suffix(1);
    std::string out;
    for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
  }

  static bool EvalFeature(std::string_view feat,
                          const MediaEvaluationContext& ctx) {
    std::string f = TrimLower(feat);
    if (f.size() >= 2 && f.front() == '(' && f.back() == ')') {
      f = TrimLower(std::string_view(f).substr(1, f.size() - 2));
    }
    size_t colon = f.find(':');
    if (colon == std::string::npos) {
      if (f == "color") return true;
      if (f == "hover") return ctx.can_hover;
      return false;
    }
    std::string key = TrimLower(std::string_view(f).substr(0, colon));
    std::string val = TrimLower(std::string_view(f).substr(colon + 1));

    auto toPx = [&](std::string_view v) -> float {
      auto d = values::specified::parse_dim(v);
      if (!d.ok) return std::strtof(std::string(v).c_str(), nullptr);
      return values::specified::dim_to_px(d, ctx.root_font_size,
                                          ctx.root_font_size,
                                          ctx.viewport_width,
                                          ctx.viewport_height);
    };

    if (key == "min-width") return ctx.viewport_width >= toPx(val);
    if (key == "max-width") return ctx.viewport_width <= toPx(val);
    if (key == "width") return std::abs(ctx.viewport_width - toPx(val)) < 0.5f;
    if (key == "min-height") return ctx.viewport_height >= toPx(val);
    if (key == "max-height") return ctx.viewport_height <= toPx(val);
    if (key == "height") return std::abs(ctx.viewport_height - toPx(val)) < 0.5f;
    if (key == "orientation") {
      if (val == "portrait") return ctx.viewport_height >= ctx.viewport_width;
      if (val == "landscape") return ctx.viewport_width > ctx.viewport_height;
      return false;
    }
    if (key == "prefers-color-scheme") {
      if (val == "dark") return ctx.prefers_dark_mode;
      if (val == "light") return !ctx.prefers_dark_mode;
      return false;
    }
    if (key == "prefers-reduced-motion") {
      if (val == "reduce") return ctx.prefers_reduced_motion;
      if (val == "no-preference") return !ctx.prefers_reduced_motion;
      return false;
    }
    if (key == "hover") {
      if (val == "hover") return ctx.can_hover;
      if (val == "none") return !ctx.can_hover;
      return false;
    }
    if (key == "min-resolution" || key == "min-device-pixel-ratio") {
      float req = std::strtof(val.c_str(), nullptr);
      if (val.find("dpi") != std::string::npos) req /= 96.0f;
      return ctx.device_pixel_ratio >= req;
    }
    return false;
  }

  static bool EvalSingleQuery(std::string_view q,
                              const MediaEvaluationContext& ctx) {
    std::string s = TrimLower(q);
    if (s.empty()) return true;
    bool negate = false;
    if (s.rfind("not ", 0) == 0) {
      negate = true;
      s = TrimLower(std::string_view(s).substr(4));
    } else if (s.rfind("only ", 0) == 0) {
      s = TrimLower(std::string_view(s).substr(5));
    }

    // Разбиваем по " and " на верхнем уровне скобок.
    bool result = true;
    size_t pos = 0;
    while (pos < s.size() && result) {
      size_t start = pos;
      int depth = 0;
      while (pos < s.size()) {
        if (s[pos] == '(') ++depth;
        else if (s[pos] == ')' && depth > 0) --depth;
        else if (depth == 0 && pos + 5 <= s.size() &&
                 s.compare(pos, 5, " and ") == 0) {
          break;
        }
        ++pos;
      }
      std::string part = TrimLower(std::string_view(s).substr(start, pos - start));
      if (pos < s.size()) pos += 5;

      if (part == "all" || part.empty()) {
        // всегда истинно
      } else if (part == "screen") {
        result = !ctx.is_print;
      } else if (part == "print") {
        result = ctx.is_print;
      } else if (part == "speech") {
        result = false;
      } else if (!part.empty() && part.front() == '(') {
        result = EvalFeature(part, ctx);
      } else {
        result = false;
      }
    }
    return negate ? !result : result;
  }

  std::string mCondition;
  std::vector<StyleRule> mRules;
};

}  // namespace style::stylesheets

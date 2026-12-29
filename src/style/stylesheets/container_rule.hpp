/* MPL 2.0 - style/stylesheets/container_rule
 *
 * Правило @container (CSS Containment Module Level 3, перевод
 * servo/components/style/stylesheets/container_rule.rs).
 */
#pragma once

#include <cctype>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "style/stylesheets/style_rule.hpp"
#include "style/values/specified/length.hpp"

namespace style::stylesheets {

struct ContainerContext {
  std::string name;
  float inline_size{0.0f};
  float block_size{0.0f};
};

class ContainerRule {
 public:
  void set_name(std::string_view n) { mName.assign(n); }
  const std::string& name() const noexcept { return mName; }
  void set_condition(std::string_view cond) { mCondition.assign(cond); }
  const std::string& condition() const noexcept { return mCondition; }

  std::vector<StyleRule>& rules() noexcept { return mRules; }
  const std::vector<StyleRule>& rules() const noexcept { return mRules; }

  bool evaluate(const ContainerContext& ctx) const {
    if (!mName.empty() && mName != ctx.name) return false;
    std::string s;
    for (unsigned char c : mCondition) s.push_back(static_cast<char>(std::tolower(c)));
    auto trim = [](std::string_view v) {
      while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.remove_prefix(1);
      while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.remove_suffix(1);
      return std::string(v);
    };
    s = trim(s);
    if (s.size() >= 2 && s.front() == '(' && s.back() == ')') {
      s = trim(std::string_view(s).substr(1, s.size() - 2));
    }
    size_t colon = s.find(':');
    if (colon == std::string::npos) return true;
    std::string key = trim(std::string_view(s).substr(0, colon));
    std::string val = trim(std::string_view(s).substr(colon + 1));
    auto d = values::specified::parse_dim(val);
    float px = d.ok ? values::specified::dim_to_px(d) : std::strtof(val.c_str(), nullptr);

    if (key == "min-width" || key == "min-inline-size") return ctx.inline_size >= px;
    if (key == "max-width" || key == "max-inline-size") return ctx.inline_size <= px;
    if (key == "min-height" || key == "min-block-size") return ctx.block_size >= px;
    if (key == "max-height" || key == "max-block-size") return ctx.block_size <= px;
    return true;
  }

 private:
  std::string mName;
  std::string mCondition;
  std::vector<StyleRule> mRules;
};

}  // namespace style::stylesheets

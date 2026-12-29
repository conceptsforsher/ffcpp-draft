/* MPL 2.0 - style/stylesheets/layer_rule
 *
 * Правило @layer (CSS Cascade Layers Level 5, перевод
 * servo/components/style/stylesheets/layer_rule.rs).
 */
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "style/stylesheets/style_rule.hpp"

namespace style::stylesheets {

class LayerRule {
 public:
  void add_name_segment(std::string_view seg) {
    if (!seg.empty()) mSegments.emplace_back(seg);
  }

  std::string full_name() const {
    std::string out;
    for (size_t i = 0; i < mSegments.size(); ++i) {
      if (i > 0) out.push_back('.');
      out.append(mSegments[i]);
    }
    return out;
  }

  const std::vector<std::string>& segments() const noexcept { return mSegments; }
  std::vector<StyleRule>& rules() noexcept { return mRules; }
  const std::vector<StyleRule>& rules() const noexcept { return mRules; }

 private:
  std::vector<std::string> mSegments;
  std::vector<StyleRule> mRules;
};

}  // namespace style::stylesheets

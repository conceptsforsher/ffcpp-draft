/* MPL 2.0 - style/stylesheets/keyframes_rule
 *
 * Правило @keyframes (CSS Animations Level 1, перевод
 * servo/components/style/stylesheets/keyframes_rule.rs).
 */
#pragma once

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include "style/properties/properties.hpp"

namespace style::stylesheets {

struct Keyframe {
  float offset{0.0f};  // 0.0 .. 1.0
  properties::PropertyDeclarationBlock block;
};

class KeyframesRule {
 public:
  void set_name(std::string_view n) { mName.assign(n); }
  const std::string& name() const noexcept { return mName; }

  void add_keyframe(float offset, properties::PropertyDeclarationBlock block) {
    Keyframe kf;
    kf.offset = std::clamp(offset, 0.0f, 1.0f);
    kf.block = std::move(block);
    mKeyframes.push_back(std::move(kf));
    std::stable_sort(mKeyframes.begin(), mKeyframes.end(),
                     [](const Keyframe& a, const Keyframe& b) {
                       return a.offset < b.offset;
                     });
  }

  size_t keyframe_count() const noexcept { return mKeyframes.size(); }
  const std::vector<Keyframe>& keyframes() const noexcept { return mKeyframes; }

 private:
  std::string mName;
  std::vector<Keyframe> mKeyframes;
};

}  // namespace style::stylesheets

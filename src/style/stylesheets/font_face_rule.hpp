/* MPL 2.0 - style/stylesheets/font_face_rule
 *
 * Правило @font-face (перевод servo/components/style/font_face.rs).
 */
#pragma once

#include <string>
#include <string_view>

#include "style/values/specified/font.hpp"

namespace style::stylesheets {

class FontFaceRule {
 public:
  void set_family(std::string_view fam) { mFamily.assign(fam); }
  const std::string& family() const noexcept { return mFamily; }

  void set_src(std::string_view src) { mSrc.assign(src); }
  const std::string& src() const noexcept { return mSrc; }

  void set_weight(float min_w, float max_w) noexcept {
    mWeightMin = min_w;
    mWeightMax = max_w;
  }

  void set_stretch(float min_s, float max_s) noexcept {
    mStretchMin = min_s;
    mStretchMax = max_s;
  }

  void set_style(values::specified::FontStyle st) noexcept { mStyle = st; }
  values::specified::FontStyle style() const noexcept { return mStyle; }

  bool matches(float weight, float stretch,
               values::specified::FontStyle st) const noexcept {
    return weight >= mWeightMin && weight <= mWeightMax &&
           stretch >= mStretchMin && stretch <= mStretchMax &&
           st == mStyle;
  }

 private:
  std::string mFamily;
  std::string mSrc;
  float mWeightMin{400.0f};
  float mWeightMax{400.0f};
  float mStretchMin{50.0f};
  float mStretchMax{200.0f};
  values::specified::FontStyle mStyle{values::specified::FontStyle::Normal};
};

}  // namespace style::stylesheets

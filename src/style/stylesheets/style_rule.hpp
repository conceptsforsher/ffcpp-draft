/* MPL 2.0 - style/stylesheets/style_rule
 *
 * Правило стилей CSSStyleRule (перевод servo/components/style/stylesheets/style_rule.rs).
 */
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "style/properties/properties.hpp"
#include "style/selectors/selector.hpp"

namespace style::stylesheets {

class StyleRule {
 public:
  void set_selector_text(std::string_view text) {
    mSelectorText.assign(text);
    mSelectorList = selectors::parse_selector_list(text);
  }

  const std::string& selector_text() const noexcept { return mSelectorText; }
  const selectors::SelectorList& parsed_selectors() const noexcept {
    return mSelectorList;
  }
  const std::vector<selectors::Selector>& selectors() const noexcept {
    return mSelectorList.selectors;
  }

  selectors::Specificity compute_specificity(std::string_view sel) const {
    return selectors::compute_specificity_string(sel);
  }

  properties::PropertyDeclarationBlock& declarations() noexcept {
    return mBlock;
  }
  const properties::PropertyDeclarationBlock& declarations() const noexcept {
    return mBlock;
  }

  std::string layer_name;
  uint32_t source_order{0};

 private:
  std::string mSelectorText;
  selectors::SelectorList mSelectorList;
  properties::PropertyDeclarationBlock mBlock;
};

}  // namespace style::stylesheets

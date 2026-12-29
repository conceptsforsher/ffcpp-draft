/* MPL 2.0 - style/traversal
 *
 * Обход дерева DOM для расчёта стилей (перевод servo/components/style/traversal.rs).
 */
#pragma once

#include "style/gecko/wrapper.hpp"
#include "style/stylist.hpp"

namespace style {

class StyleTraversal {
 public:
  void traverse(const Stylist& stylist, gecko::GeckoNode& root) const {
    stylist.style_tree(root);
  }
};

}  // namespace style

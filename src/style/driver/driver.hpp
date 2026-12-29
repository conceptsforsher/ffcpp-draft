/* MPL 2.0 - style/driver
 *
 * Оркестратор перерасчёта стилей при изменении вьюпорта/DOM
 * (перевод servo/components/style/driver.rs).
 */
#pragma once

#include "style/stylist.hpp"
#include "style/traversal/traversal.hpp"

namespace style {

class StyleDriver {
 public:
  void handle_viewport_change(float width, float height) {
    auto ctx = mStylist.media_context();
    ctx.viewport_width = width;
    ctx.viewport_height = height;
    mStylist.set_media_context(ctx);
  }

  Stylist& stylist() noexcept { return mStylist; }
  const Stylist& stylist() const noexcept { return mStylist; }

  void restyle(gecko::GeckoNode& root) const {
    mTraversal.traverse(mStylist, root);
  }

 private:
  Stylist mStylist;
  StyleTraversal mTraversal;
};

}  // namespace style

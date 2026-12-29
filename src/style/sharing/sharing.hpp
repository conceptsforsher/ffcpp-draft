/* MPL 2.0 - style/sharing
 *
 * Кэш разделения вычисленных стилей между схожими элементами
 * (перевод servo/components/style/sharing/mod.rs).
 */
#pragma once

#include <string>
#include <vector>

#include "style/gecko/wrapper.hpp"
#include "style/values/computed/types.hpp"

namespace style {

struct StyleSharingCandidate {
  std::string tag_name;
  std::vector<std::string> class_list;
  uint32_t state_flags{0};
  const gecko::GeckoNode* parent{nullptr};
  values::computed::ComputedValues computed;
};

class StyleSharingCache {
 public:
  static constexpr size_t kMaxEntries = 16;

  // Проверка, можно ли переиспользовать вычисленный стиль для узла.
  const values::computed::ComputedValues* lookup(
      const gecko::GeckoNode& node) const noexcept {
    // Не разделяем стиль при наличии ID, inline-стиля или нестандартных атрибутов.
    if (!node.id_.empty() || !node.inline_style_.empty() ||
        !node.attributes_.empty()) {
      return nullptr;
    }
    for (const auto& c : mEntries) {
      if (c.parent == node.parent_ && c.tag_name == node.tag_name_ &&
          c.state_flags == node.state_flags_ &&
          c.class_list == node.class_list_) {
        return &c.computed;
      }
    }
    return nullptr;
  }

  void insert(const gecko::GeckoNode& node,
              const values::computed::ComputedValues& computed) {
    if (!node.id_.empty() || !node.inline_style_.empty() ||
        !node.attributes_.empty()) {
      return;
    }
    if (mEntries.size() >= kMaxEntries) {
      mEntries.erase(mEntries.begin());
    }
    mEntries.push_back(
        {node.tag_name_, node.class_list_, node.state_flags_, node.parent_, computed});
  }

  size_t size() const noexcept { return mEntries.size(); }
  void clear() noexcept { mEntries.clear(); }

 private:
  std::vector<StyleSharingCandidate> mEntries;
};

}  // namespace style

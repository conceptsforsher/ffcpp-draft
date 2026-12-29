/* MPL 2.0 - style/invalidation
 *
 * Карта зависимостей инвалидации стилей (перевод
 * servo/components/style/invalidation/element/invalidation_map.rs).
 */
#pragma once

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace style::invalidation {

class InvalidationMap {
 public:
  // Регистрация зависимости: при изменении ключа (".foo", "#bar", "[attr]")
  // требуется перерасчёт стилей для указанного селектора.
  void add_dependency(std::string_view trigger, std::string_view selector) {
    std::string key(trigger);
    if (!key.empty() && (key[0] == '.' || key[0] == '#')) {
      key.erase(key.begin());
    }
    if (!key.empty()) {
      mDeps[key].emplace_back(selector);
    }
  }

  std::vector<std::string> selectors_for_key(std::string_view key) const {
    auto it = mDeps.find(std::string(key));
    if (it == mDeps.end()) return {};
    return it->second;
  }

  void clear() { mDeps.clear(); }
  size_t size() const noexcept { return mDeps.size(); }

 private:
  std::unordered_map<std::string, std::vector<std::string>> mDeps;
};

}  // namespace style::invalidation

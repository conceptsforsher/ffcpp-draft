/* MPL 2.0 - style/rule_tree
 *
 * Префиксное дерево правил Stylo (перевод servo/components/style/rule_tree/mod.rs).
 * Обеспечивает интернирование путей каскада и быстрое разделение цепочек правил.
 */
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "style/properties/properties.hpp"

namespace style {

enum class CascadeLevel : uint8_t {
  UANormal = 0,
  UserNormal,
  AuthorNormal,
  StyleAttributeNormal,
  Animations,
  AuthorImportant,
  StyleAttributeImportant,
  UserImportant,
  UAImportant,
  Transitions,
};

struct RuleNode {
  const properties::PropertyDeclarationBlock* source{nullptr};
  CascadeLevel level{CascadeLevel::AuthorNormal};
  RuleNode* parent{nullptr};
  std::vector<std::unique_ptr<RuleNode>> children;
};

class RuleTree {
 public:
  RuleTree() : mRoot(std::make_unique<RuleNode>()) {}

  RuleNode* root() const noexcept { return mRoot.get(); }
  size_t size() const noexcept { return mNodeCount; }

  // Вставка цепочки (block, level) от корня с переиспользованием существующих узлов.
  RuleNode* insert_ordered_rules(
      const std::vector<std::pair<const properties::PropertyDeclarationBlock*,
                                  CascadeLevel>>& rules) {
    RuleNode* cur = mRoot.get();
    for (const auto& [block, level] : rules) {
      RuleNode* found = nullptr;
      for (const auto& ch : cur->children) {
        if (ch->source == block && ch->level == level) {
          found = ch.get();
          break;
        }
      }
      if (found) {
        cur = found;
      } else {
        auto node = std::make_unique<RuleNode>();
        node->source = block;
        node->level = level;
        node->parent = cur;
        cur->children.push_back(std::move(node));
        cur = cur->children.back().get();
        ++mNodeCount;
      }
    }
    return cur;
  }

 private:
  std::unique_ptr<RuleNode> mRoot;
  size_t mNodeCount{1};
};

}  // namespace style

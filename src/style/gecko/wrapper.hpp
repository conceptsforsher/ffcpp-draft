/* MPL 2.0 - style/gecko/wrapper
 *
 * Обёртка DOM-узла для движка Stylo (перевод servo/components/style/gecko/wrapper.rs).
 * Поддерживает навигацию по дереву, атрибуты, классы, состояния псевдоклассов
 * (:hover, :focus, :active, :checked, :disabled, :link, :visited) и inline-стили.
 */
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "style/values/computed/types.hpp"

namespace style::gecko {

// Битовые флаги динамического состояния элемента (аналог ElementState в Stylo).
enum ElementStateFlags : uint32_t {
  STATE_NONE = 0,
  STATE_HOVER = 1u << 0,
  STATE_ACTIVE = 1u << 1,
  STATE_FOCUS = 1u << 2,
  STATE_FOCUS_VISIBLE = 1u << 3,
  STATE_FOCUS_WITHIN = 1u << 4,
  STATE_CHECKED = 1u << 5,
  STATE_DISABLED = 1u << 6,
  STATE_ENABLED = 1u << 7,
  STATE_LINK = 1u << 8,
  STATE_VISITED = 1u << 9,
  STATE_TARGET = 1u << 10,
  STATE_REQUIRED = 1u << 11,
  STATE_INVALID = 1u << 12,
};

class GeckoNode {
 public:
  std::string tag_name_;
  std::string id_;
  std::vector<std::string> class_list_;
  std::unordered_map<std::string, std::string> attributes_;
  std::string text_content_;
  std::string inline_style_;
  bool is_text_{false};
  uint32_t state_flags_{STATE_NONE};

  GeckoNode* parent_{nullptr};
  std::vector<std::unique_ptr<GeckoNode>> children_;
  values::computed::ComputedValues computed_style_;

  const char* tag_name() const noexcept { return tag_name_.c_str(); }
  bool is_element() const noexcept { return !is_text_ && !tag_name_.empty(); }
  bool is_text_node() const noexcept { return is_text_; }

  bool has_attr(std::string_view name) const {
    if (name == "id" && !id_.empty()) return true;
    if (name == "class" && !class_list_.empty()) return true;
    if (name == "style" && !inline_style_.empty()) return true;
    return attributes_.find(std::string(name)) != attributes_.end();
  }

  std::string get_attr(std::string_view name) const {
    if (name == "id" && !id_.empty()) return id_;
    if (name == "style" && !inline_style_.empty()) return inline_style_;
    if (name == "class" && !class_list_.empty()) {
      std::string joined;
      for (size_t i = 0; i < class_list_.size(); ++i) {
        if (i > 0) joined.push_back(' ');
        joined.append(class_list_[i]);
      }
      return joined;
    }
    auto it = attributes_.find(std::string(name));
    return it != attributes_.end() ? it->second : std::string{};
  }

  bool has_class(std::string_view cls) const {
    return std::find(class_list_.begin(), class_list_.end(), cls) !=
           class_list_.end();
  }

  bool has_state(uint32_t flag) const noexcept {
    return (state_flags_ & flag) != 0;
  }

  GeckoNode* parent_element() const noexcept {
    return (parent_ && parent_->is_element()) ? parent_ : nullptr;
  }

  GeckoNode* first_child() const noexcept {
    return children_.empty() ? nullptr : children_.front().get();
  }

  GeckoNode* last_child() const noexcept {
    return children_.empty() ? nullptr : children_.back().get();
  }

  GeckoNode* next_sibling() const noexcept {
    if (!parent_) return nullptr;
    const auto& sibs = parent_->children_;
    for (size_t i = 0; i + 1 < sibs.size(); ++i) {
      if (sibs[i].get() == this) return sibs[i + 1].get();
    }
    return nullptr;
  }

  GeckoNode* prev_sibling() const noexcept {
    if (!parent_) return nullptr;
    const auto& sibs = parent_->children_;
    for (size_t i = 1; i < sibs.size(); ++i) {
      if (sibs[i].get() == this) return sibs[i - 1].get();
    }
    return nullptr;
  }

  GeckoNode* next_element_sibling() const noexcept {
    GeckoNode* n = next_sibling();
    while (n && !n->is_element()) n = n->next_sibling();
    return n;
  }

  GeckoNode* prev_element_sibling() const noexcept {
    GeckoNode* n = prev_sibling();
    while (n && !n->is_element()) n = n->prev_sibling();
    return n;
  }

  // 1-индексированная позиция среди дочерних элементов родителя (:nth-child).
  int32_t child_element_index() const noexcept {
    if (!parent_) return 1;
    int32_t idx = 0;
    for (const auto& ch : parent_->children_) {
      if (!ch->is_element()) continue;
      ++idx;
      if (ch.get() == this) return idx;
    }
    return 0;
  }

  int32_t child_element_index_from_end() const noexcept {
    if (!parent_) return 1;
    int32_t idx = 0;
    for (size_t i = parent_->children_.size(); i > 0; --i) {
      const auto& ch = parent_->children_[i - 1];
      if (!ch->is_element()) continue;
      ++idx;
      if (ch.get() == this) return idx;
    }
    return 0;
  }

  int32_t of_type_index() const noexcept {
    if (!parent_) return 1;
    int32_t idx = 0;
    for (const auto& ch : parent_->children_) {
      if (!ch->is_element() || ch->tag_name_ != tag_name_) continue;
      ++idx;
      if (ch.get() == this) return idx;
    }
    return 0;
  }

  int32_t of_type_index_from_end() const noexcept {
    if (!parent_) return 1;
    int32_t idx = 0;
    for (size_t i = parent_->children_.size(); i > 0; --i) {
      const auto& ch = parent_->children_[i - 1];
      if (!ch->is_element() || ch->tag_name_ != tag_name_) continue;
      ++idx;
      if (ch.get() == this) return idx;
    }
    return 0;
  }

  bool is_empty_node() const noexcept {
    for (const auto& ch : children_) {
      if (ch->is_element()) return false;
      if (ch->is_text_ && !ch->text_content_.empty()) return false;
    }
    return true;
  }
};

}  // namespace style::gecko

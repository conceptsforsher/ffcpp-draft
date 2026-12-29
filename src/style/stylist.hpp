/* MPL 2.0 - style/stylist
 *
 * Главный движок каскада и сопоставления стилей Stylo
 * (перевод servo/components/style/stylist.rs и matching.rs).
 * Включает:
 *   - таблицу стилей браузера по умолчанию (User-Agent HTML5 CSS)
 *   - индексную структуру SelectorMap (корзины по ID, классам, тегам, universal)
 *   - каскад Origin (UA < User < Author) + @layer + Specificity + SourceOrder + !important
 *   - inline style="" и наследование + CSS Custom Properties (--* / var())
 *   - кэш разделения стилей (StyleSharingCache) и Bloom-фильтр предков
 */
#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "style/gecko/wrapper.hpp"
#include "style/invalidation/invalidation.hpp"
#include "style/rule_tree/rule_tree.hpp"
#include "style/selectors/selector.hpp"
#include "style/sharing/sharing.hpp"
#include "style/stylesheets/media_rule.hpp"
#include "style/stylesheets/stylesheets.hpp"
#include "style/values/computed/types.hpp"

namespace style {

class Stylist {
 public:
  Stylist();

  // Добавление и очистка таблиц стилей.
  void add_stylesheet(std::shared_ptr<stylesheets::Stylesheet> sheet);
  void add_css(std::string_view css_text,
               stylesheets::Origin origin = stylesheets::Origin::Author);
  void clear_author_stylesheets();

  size_t stylesheet_count() const noexcept { return mSheets.size(); }

  // Настройка параметров вьюпорта / медиа-контекста.
  void set_media_context(const stylesheets::MediaEvaluationContext& ctx);
  const stylesheets::MediaEvaluationContext& media_context() const noexcept {
    return mMediaCtx;
  }

  // Полный расчёт вычисленных стилей для одного узла (с учётом родителя и @container стека).
  values::computed::ComputedValues compute_style(
      const gecko::GeckoNode& node,
      const values::computed::ComputedValues* parent_style = nullptr,
      const std::vector<stylesheets::ContainerContext>* containers = nullptr) const;

  // Вычисление стилей псевдоэлемента ::before или ::after (возвращает nullopt, если content не задан).
  std::optional<values::computed::ComputedValues> compute_pseudo_style(
      const gecko::GeckoNode& node,
      std::string_view pseudo_name,
      const values::computed::ComputedValues& originating_style) const;

  // Рекурсивный расчёт стилей всего поддерева DOM с кэшем разделения и Bloom-фильтром.
  void style_tree(gecko::GeckoNode& root) const;

  // Загрузка встроенной UA-таблицы стилей HTML5 (соответствует layout/style/res/html.css).
  void install_default_ua_stylesheet();

  // Поиск правила @keyframes по имени и вычисление интерполированного состояния на момент elapsed_s.
  const stylesheets::KeyframesRule* find_keyframes(std::string_view name) const;
  bool apply_keyframe_animation(
      float elapsed_s, values::computed::ComputedValues& style,
      const values::computed::ComputedValues* parent_style = nullptr) const;

  // CSS Transitions Level 1: интерполяция между предыдущим и целевым стилем.
  static bool apply_transition(
      const values::computed::ComputedValues& from_style,
      const values::computed::ComputedValues& to_style,
      float elapsed_s,
      values::computed::ComputedValues& out_style);

  const invalidation::InvalidationMap& invalidation_map() const noexcept {
    return mInvalidationMap;
  }

 private:
  struct IndexedRule {
    selectors::Selector selector;
    const properties::PropertyDeclarationBlock* block{nullptr};
    stylesheets::Origin origin{stylesheets::Origin::Author};
    uint32_t layer_priority{0};  // Больше = выше приоритет (unlayered > named layers)
    uint32_t global_order{0};
  };

  void rebuild_cascade_data();
  void index_style_rule(const stylesheets::StyleRule& rule,
                        stylesheets::Origin origin,
                        const std::unordered_map<std::string, uint32_t>& layerRank,
                        uint32_t unlayeredRank,
                        uint32_t& globalOrder);

  std::vector<std::shared_ptr<stylesheets::Stylesheet>> mSheets;
  std::shared_ptr<stylesheets::Stylesheet> mUaSheet;
  stylesheets::MediaEvaluationContext mMediaCtx;

  // Корзины SelectorMap для O(1) отбора кандидатов.
  std::unordered_map<std::string, std::vector<IndexedRule>> mIdMap;
  std::unordered_map<std::string, std::vector<IndexedRule>> mClassMap;
  std::unordered_map<std::string, std::vector<IndexedRule>> mTagMap;
  std::vector<IndexedRule> mUniversalRules;
  std::vector<IndexedRule> mBeforeRules;
  std::vector<IndexedRule> mAfterRules;

  invalidation::InvalidationMap mInvalidationMap;
  bool mDirty{true};
};

}  // namespace style

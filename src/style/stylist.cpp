/* MPL 2.0 - style/stylist
 *
 * Реализация Stylist: UA-таблица стилей HTML5 (layout/style/res/html.css),
 * индексация SelectorMap, каскадирование (@layer + specificity + !important),
 * подстановка --var() и рекурсивный обход DOM.
 */
#include "style/stylist.hpp"

#include <algorithm>
#include <cctype>
#include <map>

namespace style {

namespace {

std::string ToLower(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

// Упрощённая, но аутентичная UA-таблица стилей HTML5 (по мотивам layout/style/res/html.css).
constexpr const char* kDefaultHtmlUaCss = R"CSS(
html, body, div, section, article, main, header, footer, nav, aside,
p, blockquote, pre, figure, figcaption, hr, form, fieldset, address,
ul, ol, dl, dt, dd, h1, h2, h3, h4, h5, h6 {
  display: block;
}
head, title, meta, link, style, script, noscript, template {
  display: none;
}
body {
  margin: 8px;
  font-size: 16px;
  color: black;
}
h1 { font-size: 32px; font-weight: bold; margin-top: 21px; margin-bottom: 21px; }
h2 { font-size: 24px; font-weight: bold; margin-top: 19px; margin-bottom: 19px; }
h3 { font-size: 19px; font-weight: bold; margin-top: 18px; margin-bottom: 18px; }
h4 { font-size: 16px; font-weight: bold; margin-top: 21px; margin-bottom: 21px; }
h5 { font-size: 13px; font-weight: bold; margin-top: 22px; margin-bottom: 22px; }
h6 { font-size: 11px; font-weight: bold; margin-top: 24px; margin-bottom: 24px; }
p { margin-top: 16px; margin-bottom: 16px; }
ul, ol { margin-top: 16px; margin-bottom: 16px; padding-left: 40px; }
li { display: list-item; }
b, strong { font-weight: bold; }
i, em, cite, var { font-style: italic; }
code, pre, kbd, samp, tt { font-family: monospace; }
pre { white-space: pre; margin-top: 16px; margin-bottom: 16px; }
a { color: #0000ee; text-decoration-line: underline; }
table { display: table; border-collapse: separate; }
thead { display: table-header-group; }
tbody { display: table-row-group; }
tfoot { display: table-footer-group; }
tr { display: table-row; }
td, th { display: table-cell; padding: 2px; }
th { font-weight: bold; text-align: center; }
button, input, select, textarea { display: inline-block; }
hr { border-top: 1px solid gray; margin-top: 8px; margin-bottom: 8px; }
)CSS";

struct CascadeCandidate {
  uint8_t originRank{0};      // 0=UA, 1=User, 2=Author, 3=Inline
  bool important{false};
  uint32_t layerPriority{0};
  selectors::Specificity specificity{};
  uint32_t order{0};
  std::string name;
  std::string value;
};

// Сравнение приоритетов двух деклараций по CSS Cascade Level 5 §6.1.
bool HigherPriority(const CascadeCandidate& a, const CascadeCandidate& b) noexcept {
  // Возвращает true, если `a` имеет МЕНЬШИЙ приоритет чем `b` (для std::sort по возрастанию).
  if (a.important != b.important) {
    return !a.important;  // !important всегда побеждает обычные
  }
  if (!a.important) {
    // Обычные: UA < User < Author < Inline; внутри origin: named layers < unlayered.
    if (a.originRank != b.originRank) return a.originRank < b.originRank;
    if (a.layerPriority != b.layerPriority) return a.layerPriority < b.layerPriority;
  } else {
    // !important: обратный порядок origin (Author < Inline < User < UA) и слоёв!
    auto impOrigin = [](uint8_t r) -> uint8_t {
      if (r == 0) return 3;  // UA !important — наивысший
      if (r == 1) return 2;  // User !important
      if (r == 3) return 1;  // Inline !important
      return 0;              // Author !important
    };
    uint8_t oa = impOrigin(a.originRank);
    uint8_t ob = impOrigin(b.originRank);
    if (oa != ob) return oa < ob;
    if (a.layerPriority != b.layerPriority) return a.layerPriority > b.layerPriority;
  }
  if (a.specificity != b.specificity) return a.specificity < b.specificity;
  return a.order < b.order;
}

}  // namespace

Stylist::Stylist() = default;

void Stylist::install_default_ua_stylesheet() {
  mUaSheet = stylesheets::Stylesheet::parse(kDefaultHtmlUaCss,
                                            stylesheets::Origin::UserAgent);
  mDirty = true;
  rebuild_cascade_data();
}

void Stylist::add_stylesheet(std::shared_ptr<stylesheets::Stylesheet> sheet) {
  if (!sheet) return;
  mSheets.push_back(std::move(sheet));
  mDirty = true;
  rebuild_cascade_data();
}

void Stylist::add_css(std::string_view css_text, stylesheets::Origin origin) {
  add_stylesheet(stylesheets::Stylesheet::parse(css_text, origin));
}

void Stylist::clear_author_stylesheets() {
  mSheets.erase(
      std::remove_if(mSheets.begin(), mSheets.end(),
                     [](const auto& s) {
                       return s->origin == stylesheets::Origin::Author;
                     }),
      mSheets.end());
  mDirty = true;
  rebuild_cascade_data();
}

void Stylist::set_media_context(const stylesheets::MediaEvaluationContext& ctx) {
  mMediaCtx = ctx;
  mDirty = true;
  rebuild_cascade_data();
}

void Stylist::index_style_rule(
    const stylesheets::StyleRule& rule, stylesheets::Origin origin,
    const std::unordered_map<std::string, uint32_t>& layerRank,
    uint32_t unlayeredRank, uint32_t& globalOrder) {
  uint32_t lprio = unlayeredRank;
  if (!rule.layer_name.empty()) {
    auto it = layerRank.find(rule.layer_name);
    if (it != layerRank.end()) lprio = it->second;
  }

  for (const auto& sel : rule.selectors()) {
    // Пропускаем правила псевдоэлементов при основном матчинге элемента.
    if (!sel.pseudoElement.empty()) continue;

    IndexedRule ir;
    ir.selector = sel;
    ir.block = &rule.declarations();
    ir.origin = origin;
    ir.layer_priority = lprio;
    ir.global_order = ++globalOrder;

    // Регистрация в InvalidationMap.
    std::string idKey = selectors::rightmost_key_id(sel);
    std::string clsKey = selectors::rightmost_key_class(sel);
    std::string tagKey = selectors::rightmost_key_tag(sel);

    if (!idKey.empty()) {
      mInvalidationMap.add_dependency("#" + idKey, sel.rawText);
      mIdMap[idKey].push_back(std::move(ir));
    } else if (!clsKey.empty()) {
      mInvalidationMap.add_dependency("." + clsKey, sel.rawText);
      mClassMap[clsKey].push_back(std::move(ir));
    } else if (!tagKey.empty()) {
      mTagMap[ToLower(tagKey)].push_back(std::move(ir));
    } else {
      mUniversalRules.push_back(std::move(ir));
    }
  }
}

void Stylist::rebuild_cascade_data() {
  mIdMap.clear();
  mClassMap.clear();
  mTagMap.clear();
  mUniversalRules.clear();
  mInvalidationMap.clear();

  // Собираем глобальный порядок слоёв @layer по всем таблицам.
  std::unordered_map<std::string, uint32_t> layerRank;
  uint32_t nextLayer = 1;
  auto collectLayers = [&](const stylesheets::Stylesheet& s) {
    for (const auto& lname : s.layer_order) {
      if (layerRank.find(lname) == layerRank.end()) {
        layerRank[lname] = nextLayer++;
      }
    }
  };
  if (mUaSheet) collectLayers(*mUaSheet);
  for (const auto& s : mSheets) collectLayers(*s);
  const uint32_t unlayeredRank = nextLayer + 1000;

  uint32_t globalOrder = 0;
  auto processSheet = [&](const stylesheets::Stylesheet& s) {
    for (const auto& r : s.style_rules) {
      index_style_rule(r, s.origin, layerRank, unlayeredRank, globalOrder);
    }
    for (const auto& mr : s.media_rules) {
      if (mr.evaluate(mMediaCtx)) {
        for (const auto& r : mr.rules()) {
          index_style_rule(r, s.origin, layerRank, unlayeredRank, globalOrder);
        }
      }
    }
  };

  if (mUaSheet) processSheet(*mUaSheet);
  for (const auto& s : mSheets) processSheet(*s);
  mDirty = false;
}

values::computed::ComputedValues Stylist::compute_style(
    const gecko::GeckoNode& node,
    const values::computed::ComputedValues* parent_style) const {
  values::computed::ComputedValues out =
      parent_style ? values::computed::ComputedValues::inherit_from(*parent_style)
                   : values::computed::ComputedValues{};

  if (!node.is_element()) {
    return out;
  }

  selectors::AncestorBloomFilter bloom;
  bloom.build_for_ancestors(node);

  std::vector<CascadeCandidate> candidates;
  auto appendBlock = [&](const properties::PropertyDeclarationBlock& block,
                         uint8_t originRank, uint32_t layerPrio,
                         selectors::Specificity spec, uint32_t orderBase) {
    uint32_t declIdx = 0;
    for (const auto& decl : block.declarations()) {
      ++declIdx;
      if (decl.is_custom()) {
        candidates.push_back({originRank, decl.important, layerPrio, spec,
                              orderBase * 1024u + declIdx, decl.name, decl.value});
        continue;
      }
      auto expanded = properties::expand_shorthand(decl.name, decl.value);
      for (auto& [lhName, lhVal] : expanded) {
        candidates.push_back({originRank, decl.important, layerPrio, spec,
                              orderBase * 1024u + declIdx, std::move(lhName),
                              std::move(lhVal)});
      }
    }
  };

  auto checkBucket = [&](const std::vector<IndexedRule>& bucket) {
    for (const auto& ir : bucket) {
      if (selectors::matches_selector(ir.selector, node, &bloom)) {
        appendBlock(*ir.block, static_cast<uint8_t>(ir.origin),
                    ir.layer_priority, ir.selector.specificity,
                    ir.global_order);
      }
    }
  };

  if (!node.id_.empty()) {
    auto it = mIdMap.find(node.id_);
    if (it != mIdMap.end()) checkBucket(it->second);
  }
  for (const auto& cls : node.class_list_) {
    auto it = mClassMap.find(cls);
    if (it != mClassMap.end()) checkBucket(it->second);
  }
  {
    auto it = mTagMap.find(ToLower(node.tag_name_));
    if (it != mTagMap.end()) checkBucket(it->second);
  }
  checkBucket(mUniversalRules);

  // Inline style="..." (высший приоритет внутри авторского каскада).
  if (!node.inline_style_.empty()) {
    auto inlineBlock =
        properties::PropertyDeclarationBlock::parse(node.inline_style_);
    appendBlock(inlineBlock, 3, 1000000u, {0, 0, 0}, 0x000FFFFFu);
  }

  // Сортировка по возрастанию приоритета каскада (последнее значение побеждает).
  std::stable_sort(candidates.begin(), candidates.end(), HigherPriority);

  // Проход 1: применяем все пользовательские переменные (--*) и разрешаем граф.
  for (const auto& c : candidates) {
    if (c.name.size() >= 2 && c.name[0] == '-' && c.name[1] == '-') {
      out.custom_properties[c.name] = c.value;
    }
  }
  properties::resolve_custom_properties_map(out.custom_properties);

  // Проход 2: сначала применяем font-size, чтобы единицы em зависели от актуального font-size.
  for (const auto& c : candidates) {
    if (c.name == "font-size") {
      properties::apply_property_to_computed(
          c.name, c.value, out, parent_style, mMediaCtx.root_font_size,
          mMediaCtx.viewport_width, mMediaCtx.viewport_height);
    }
  }

  // Проход 3: применяем color (для currentcolor в границах и фоне).
  for (const auto& c : candidates) {
    if (c.name == "color") {
      properties::apply_property_to_computed(
          c.name, c.value, out, parent_style, mMediaCtx.root_font_size,
          mMediaCtx.viewport_width, mMediaCtx.viewport_height);
    }
  }

  // Проход 4: все остальные свойства.
  for (const auto& c : candidates) {
    if ((c.name.size() >= 2 && c.name[0] == '-' && c.name[1] == '-') ||
        c.name == "font-size" || c.name == "color") {
      continue;
    }
    properties::apply_property_to_computed(
        c.name, c.value, out, parent_style, mMediaCtx.root_font_size,
        mMediaCtx.viewport_width, mMediaCtx.viewport_height);
  }

  // Актуализируем цвет границ с use_current_color == true.
  if (out.border_top.use_current_color) out.border_top.color = out.color;
  if (out.border_right.use_current_color) out.border_right.color = out.color;
  if (out.border_bottom.use_current_color) out.border_bottom.color = out.color;
  if (out.border_left.use_current_color) out.border_left.color = out.color;

  return out;
}

void Stylist::style_tree(gecko::GeckoNode& root) const {
  StyleSharingCache sharing;
  auto walk = [&](auto& self, gecko::GeckoNode& node,
                  const values::computed::ComputedValues* parentStyle) -> void {
    if (node.is_element()) {
      if (const auto* shared = sharing.lookup(node)) {
        node.computed_style_ = *shared;
      } else {
        node.computed_style_ = compute_style(node, parentStyle);
        sharing.insert(node, node.computed_style_);
      }
    } else if (parentStyle) {
      node.computed_style_ =
          values::computed::ComputedValues::inherit_from(*parentStyle);
    }
    for (auto& ch : node.children_) {
      self(self, *ch, &node.computed_style_);
    }
  };
  walk(walk, root, nullptr);
}

}  // namespace style

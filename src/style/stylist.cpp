/* MPL 2.0 - style/stylist
 *
 * Реализация Stylist: UA-таблица стилей HTML5 (layout/style/res/html.css),
 * индексация SelectorMap, каскадирование (@layer + specificity + !important),
 * подстановка --var() и рекурсивный обход DOM.
 */
#include "style/stylist.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>

#include "style/values/animated/transform.hpp"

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
    IndexedRule ir;
    ir.selector = sel;
    ir.block = &rule.declarations();
    ir.origin = origin;
    ir.layer_priority = lprio;
    ir.global_order = ++globalOrder;

    // Правила псевдоэлементов ::before / ::after индексируем в отдельные корзины.
    if (!sel.pseudoElement.empty()) {
      std::string pe = ToLower(sel.pseudoElement);
      if (pe == "before") {
        mBeforeRules.push_back(std::move(ir));
      } else if (pe == "after") {
        mAfterRules.push_back(std::move(ir));
      }
      continue;
    }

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
  mBeforeRules.clear();
  mAfterRules.clear();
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
    const values::computed::ComputedValues* parent_style,
    const std::vector<stylesheets::ContainerContext>* containers) const {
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

  // Правила @container (CSS Containment Level 3): проверяем по стеку ближайших контейнеров
  if (containers && !containers->empty()) {
    uint32_t cqOrder = 0x00080000u;
    for (const auto& sheet : mSheets) {
      for (const auto& cr : sheet->container_rules) {
        // Ищем ближайшего предка-контейнера (подходящего по имени, если имя задано)
        const stylesheets::ContainerContext* matchedCtx = nullptr;
        for (size_t i = containers->size(); i-- > 0;) {
          if (cr.name().empty() || (*containers)[i].name == cr.name()) {
            matchedCtx = &(*containers)[i];
            break;
          }
        }
        if (!matchedCtx || !cr.evaluate(*matchedCtx)) continue;
        for (const auto& rule : cr.rules()) {
          for (const auto& sel : rule.selectors()) {
            if (!sel.pseudoElement.empty()) continue;
            if (selectors::matches_selector(sel, node, &bloom)) {
              appendBlock(rule.declarations(), static_cast<uint8_t>(sheet->origin),
                          10000u, sel.specificity, ++cqOrder);
            }
          }
        }
      }
    }
  }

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

std::optional<values::computed::ComputedValues> Stylist::compute_pseudo_style(
    const gecko::GeckoNode& node, std::string_view pseudo_name,
    const values::computed::ComputedValues& originating_style) const {
  if (!node.is_element()) return std::nullopt;
  std::string pe = ToLower(pseudo_name);
  const std::vector<IndexedRule>* bucket = nullptr;
  if (pe == "before") bucket = &mBeforeRules;
  else if (pe == "after") bucket = &mAfterRules;
  else return std::nullopt;
  if (bucket->empty()) return std::nullopt;

  selectors::AncestorBloomFilter bloom;
  bloom.build_for_ancestors(node);

  std::vector<CascadeCandidate> candidates;
  bool anyRuleMatched = false;
  for (const auto& ir : *bucket) {
    if (!selectors::matches_selector(ir.selector, node, &bloom)) continue;
    anyRuleMatched = true;
    uint32_t declIdx = 0;
    for (const auto& decl : ir.block->declarations()) {
      ++declIdx;
      if (decl.is_custom()) {
        candidates.push_back({static_cast<uint8_t>(ir.origin), decl.important,
                              ir.layer_priority, ir.selector.specificity,
                              ir.global_order * 1024u + declIdx, decl.name,
                              decl.value});
        continue;
      }
      auto expanded = properties::expand_shorthand(decl.name, decl.value);
      for (auto& [lhName, lhVal] : expanded) {
        candidates.push_back({static_cast<uint8_t>(ir.origin), decl.important,
                              ir.layer_priority, ir.selector.specificity,
                              ir.global_order * 1024u + declIdx,
                              std::move(lhName), std::move(lhVal)});
      }
    }
  }
  if (!anyRuleMatched) return std::nullopt;

  std::stable_sort(candidates.begin(), candidates.end(), HigherPriority);

  values::computed::ComputedValues out =
      values::computed::ComputedValues::inherit_from(originating_style);
  for (const auto& c : candidates) {
    if (c.name.size() >= 2 && c.name[0] == '-' && c.name[1] == '-') {
      out.custom_properties[c.name] = c.value;
    }
  }
  properties::resolve_custom_properties_map(out.custom_properties);

  for (const auto& c : candidates) {
    if (c.name == "font-size") {
      properties::apply_property_to_computed(
          c.name, c.value, out, &originating_style, mMediaCtx.root_font_size,
          mMediaCtx.viewport_width, mMediaCtx.viewport_height);
    }
  }
  for (const auto& c : candidates) {
    if (c.name == "color") {
      properties::apply_property_to_computed(
          c.name, c.value, out, &originating_style, mMediaCtx.root_font_size,
          mMediaCtx.viewport_width, mMediaCtx.viewport_height);
    }
  }
  for (const auto& c : candidates) {
    if ((c.name.size() >= 2 && c.name[0] == '-' && c.name[1] == '-') ||
        c.name == "font-size" || c.name == "color") {
      continue;
    }
    properties::apply_property_to_computed(
        c.name, c.value, out, &originating_style, mMediaCtx.root_font_size,
        mMediaCtx.viewport_width, mMediaCtx.viewport_height);
  }

  if (!out.has_content) return std::nullopt;
  if (out.border_top.use_current_color) out.border_top.color = out.color;
  if (out.border_right.use_current_color) out.border_right.color = out.color;
  if (out.border_bottom.use_current_color) out.border_bottom.color = out.color;
  if (out.border_left.use_current_color) out.border_left.color = out.color;
  return out;
}

void Stylist::style_tree(gecko::GeckoNode& root) const {
  StyleSharingCache sharing;
  std::vector<stylesheets::ContainerContext> containerStack;
  auto walk = [&](auto& self, gecko::GeckoNode& node,
                  const values::computed::ComputedValues* parentStyle,
                  float availW, float availH) -> void {
    if (node.is_element()) {
      if (containerStack.empty()) {
        if (const auto* shared = sharing.lookup(node)) {
          node.computed_style_ = *shared;
        } else {
          node.computed_style_ = compute_style(node, parentStyle, &containerStack);
          sharing.insert(node, node.computed_style_);
        }
      } else {
        node.computed_style_ = compute_style(node, parentStyle, &containerStack);
      }
    } else if (parentStyle) {
      node.computed_style_ =
          values::computed::ComputedValues::inherit_from(*parentStyle);
    }

    float nextW = availW;
    float nextH = availH;
    bool pushedContainer = false;
    if (node.is_element()) {
      const auto& cs = node.computed_style_;
      if (!cs.width.is_auto) nextW = cs.width.resolve(availW);
      if (!cs.height.is_auto) nextH = cs.height.resolve(availH);
      if (cs.container_type == "inline-size" || cs.container_type == "size") {
        containerStack.push_back({cs.container_name, nextW, nextH});
        pushedContainer = true;
      }
    }
    for (auto& ch : node.children_) {
      self(self, *ch, &node.computed_style_, nextW, nextH);
    }
    if (pushedContainer) {
      containerStack.pop_back();
    }
  };
  walk(walk, root, nullptr, mMediaCtx.viewport_width, mMediaCtx.viewport_height);
}

const stylesheets::KeyframesRule* Stylist::find_keyframes(
    std::string_view name) const {
  if (name.empty() || name == "none") return nullptr;
  const stylesheets::KeyframesRule* found = nullptr;
  for (const auto& s : mSheets) {
    for (const auto& kr : s->keyframes_rules) {
      if (kr.name() == name) found = &kr;
    }
  }
  return found;
}

bool Stylist::apply_keyframe_animation(
    float elapsed_s, values::computed::ComputedValues& style,
    const values::computed::ComputedValues* parent_style) const {
  if (style.animation_name.empty() || style.animation_name == "none" ||
      style.animation_duration_s <= 0.0f) {
    return false;
  }
  const auto* rule = find_keyframes(style.animation_name);
  if (!rule || rule->keyframes().empty()) return false;

  float activeTime = elapsed_s - style.animation_delay_s;
  if (activeTime < 0.0f) return false;

  float progress = 0.0f;
  if (style.animation_iteration_count < 0.0f) {
    // infinite
    progress = std::fmod(activeTime / style.animation_duration_s, 1.0f);
    if (progress < 0.0f) progress += 1.0f;
  } else {
    float totalDur = style.animation_duration_s * style.animation_iteration_count;
    if (totalDur <= 0.0f) return false;
    if (activeTime >= totalDur) {
      progress = 1.0f;
    } else {
      progress = std::fmod(activeTime / style.animation_duration_s, 1.0f);
    }
  }

  // Выбор функции плавности CSS Easing L1
  animation::ComputedEasing easing = animation::ComputedEasing::ease();
  std::string tf = ToLower(style.animation_timing_function);
  if (tf == "linear") easing = animation::ComputedEasing::linear();
  else if (tf == "ease-in") easing = animation::ComputedEasing::ease_in();
  else if (tf == "ease-out") easing = animation::ComputedEasing::ease_out();
  else if (tf == "ease-in-out") easing = animation::ComputedEasing::ease_in_out();
  float eased = animation::apply_easing(progress, easing);

  // Определяем пару ключевых кадров [kfA, kfB] вокруг eased
  const auto& kfs = rule->keyframes();
  const stylesheets::Keyframe* kfA = &kfs.front();
  const stylesheets::Keyframe* kfB = &kfs.back();
  for (size_t i = 0; i < kfs.size(); ++i) {
    if (kfs[i].offset <= eased) kfA = &kfs[i];
    if (kfs[i].offset >= eased) {
      kfB = &kfs[i];
      break;
    }
  }

  float span = kfB->offset - kfA->offset;
  float localT = (span > 1e-6f) ? std::clamp((eased - kfA->offset) / span, 0.0f, 1.0f)
                                : 1.0f;

  // Вычисляем стили в кадрах A и B на основе текущего базового стиля
  values::computed::ComputedValues stA = style;
  values::computed::ComputedValues stB = style;
  auto applyBlock = [&](const properties::PropertyDeclarationBlock& blk,
                        values::computed::ComputedValues& target) {
    for (const auto& decl : blk.declarations()) {
      for (const auto& [lh, val] :
           properties::expand_shorthand(decl.name, decl.value)) {
        properties::apply_property_to_computed(
            lh, val, target, parent_style, mMediaCtx.root_font_size,
            mMediaCtx.viewport_width, mMediaCtx.viewport_height);
      }
    }
  };
  applyBlock(kfA->block, stA);
  applyBlock(kfB->block, stB);

  auto lerp = [](float a, float b, float t) noexcept { return a + (b - a) * t; };
  auto lerpColor = [&](const color::RGBAColor& a, const color::RGBAColor& b) {
    return color::RGBAColor{lerp(a.red, b.red, localT),
                            lerp(a.green, b.green, localT),
                            lerp(a.blue, b.blue, localT),
                            lerp(a.alpha, b.alpha, localT)};
  };

  style.opacity = lerp(stA.opacity, stB.opacity, localT);
  style.color = lerpColor(stA.color, stB.color);
  style.background_color = lerpColor(stA.background_color, stB.background_color);
  if (!stA.width.is_auto && !stB.width.is_auto &&
      !stA.width.is_percentage && !stB.width.is_percentage) {
    style.width = values::specified::LengthPercentage::px(
        lerp(stA.width.resolve(0.0f), stB.width.resolve(0.0f), localT));
  }
  if (!stA.height.is_auto && !stB.height.is_auto &&
      !stA.height.is_percentage && !stB.height.is_percentage) {
    style.height = values::specified::LengthPercentage::px(
        lerp(stA.height.resolve(0.0f), stB.height.resolve(0.0f), localT));
  }
  if (stA.left && stB.left) style.left = lerp(*stA.left, *stB.left, localT);
  if (stA.top && stB.top) style.top = lerp(*stA.top, *stB.top, localT);
  if (stA.has_transform || stB.has_transform) {
    style.has_transform = true;
    for (size_t i = 0; i < 16; ++i) {
      style.transform[i] = lerp(stA.transform[i], stB.transform[i], localT);
    }
  }
  return true;
}

bool Stylist::apply_transition(
    const values::computed::ComputedValues& from_style,
    const values::computed::ComputedValues& to_style,
    float elapsed_s,
    values::computed::ComputedValues& out_style) {
  if (to_style.transition_duration_s <= 0.0f ||
      to_style.transition_property == "none") {
    return false;
  }

  float activeTime = elapsed_s - to_style.transition_delay_s;
  float rawProgress = 0.0f;
  if (activeTime <= 0.0f) {
    rawProgress = 0.0f;
  } else if (activeTime >= to_style.transition_duration_s) {
    rawProgress = 1.0f;
  } else {
    rawProgress = activeTime / to_style.transition_duration_s;
  }

  animation::ComputedEasing easing = animation::ComputedEasing::ease();
  std::string tf = ToLower(to_style.transition_timing_function);
  if (tf == "linear") easing = animation::ComputedEasing::linear();
  else if (tf == "ease-in") easing = animation::ComputedEasing::ease_in();
  else if (tf == "ease-out") easing = animation::ComputedEasing::ease_out();
  else if (tf == "ease-in-out") easing = animation::ComputedEasing::ease_in_out();
  else if (tf.rfind("cubic-bezier(", 0) == 0 && tf.back() == ')') {
    std::string inner = tf.substr(13, tf.size() - 14);
    auto parts = cssparser::SplitTopLevel(inner, ',');
    if (parts.size() >= 4) {
      easing = animation::ComputedEasing::cubic_bezier(
          std::strtof(parts[0].c_str(), nullptr),
          std::strtof(parts[1].c_str(), nullptr),
          std::strtof(parts[2].c_str(), nullptr),
          std::strtof(parts[3].c_str(), nullptr));
    }
  } else if (tf.rfind("steps(", 0) == 0 && tf.back() == ')') {
    std::string inner = tf.substr(6, tf.size() - 7);
    auto parts = cssparser::SplitTopLevel(inner, ',');
    if (!parts.empty()) {
      int32_t steps = std::max(1, std::atoi(parts[0].c_str()));
      bool jumpStart = (parts.size() >= 2 &&
                        ToLower(parts[1]).find("start") != std::string::npos);
      easing = animation::ComputedEasing::step_count(steps, jumpStart);
    }
  }
  float t = animation::apply_easing(rawProgress, easing);

  auto allowsProp = [&](std::string_view p) {
    const std::string& tp = to_style.transition_property;
    return tp == "all" || tp == p || tp.find(p) != std::string::npos;
  };
  auto lerp = [](float a, float b, float k) noexcept { return a + (b - a) * k; };
  auto lerpColor = [&](const color::RGBAColor& a, const color::RGBAColor& b) {
    return color::RGBAColor{lerp(a.red, b.red, t), lerp(a.green, b.green, t),
                            lerp(a.blue, b.blue, t), lerp(a.alpha, b.alpha, t)};
  };

  out_style = to_style;
  bool changed = false;
  if (allowsProp("opacity") && std::fabs(from_style.opacity - to_style.opacity) > 1e-4f) {
    out_style.opacity = lerp(from_style.opacity, to_style.opacity, t);
    changed = true;
  }
  if (allowsProp("color") &&
      (std::fabs(from_style.color.red - to_style.color.red) > 1e-4f ||
       std::fabs(from_style.color.green - to_style.color.green) > 1e-4f ||
       std::fabs(from_style.color.blue - to_style.color.blue) > 1e-4f ||
       std::fabs(from_style.color.alpha - to_style.color.alpha) > 1e-4f)) {
    out_style.color = lerpColor(from_style.color, to_style.color);
    changed = true;
  }
  if (allowsProp("background-color") &&
      (std::fabs(from_style.background_color.red - to_style.background_color.red) > 1e-4f ||
       std::fabs(from_style.background_color.green - to_style.background_color.green) > 1e-4f ||
       std::fabs(from_style.background_color.blue - to_style.background_color.blue) > 1e-4f ||
       std::fabs(from_style.background_color.alpha - to_style.background_color.alpha) > 1e-4f)) {
    out_style.background_color = lerpColor(from_style.background_color, to_style.background_color);
    changed = true;
  }
  if (allowsProp("width") && !from_style.width.is_auto && !to_style.width.is_auto &&
      !from_style.width.is_percentage && !to_style.width.is_percentage) {
    float fw = from_style.width.resolve(0.0f);
    float tw = to_style.width.resolve(0.0f);
    if (std::fabs(fw - tw) > 1e-3f) {
      out_style.width = values::specified::LengthPercentage::px(lerp(fw, tw, t));
      changed = true;
    }
  }
  if (allowsProp("height") && !from_style.height.is_auto && !to_style.height.is_auto &&
      !from_style.height.is_percentage && !to_style.height.is_percentage) {
    float fh = from_style.height.resolve(0.0f);
    float th = to_style.height.resolve(0.0f);
    if (std::fabs(fh - th) > 1e-3f) {
      out_style.height = values::specified::LengthPercentage::px(lerp(fh, th, t));
      changed = true;
    }
  }
  if (allowsProp("font-size") && std::fabs(from_style.font_size - to_style.font_size) > 1e-3f) {
    out_style.font_size = lerp(from_style.font_size, to_style.font_size, t);
    changed = true;
  }
  if (allowsProp("left") && from_style.left && to_style.left &&
      std::fabs(*from_style.left - *to_style.left) > 1e-3f) {
    out_style.left = lerp(*from_style.left, *to_style.left, t);
    changed = true;
  }
  if (allowsProp("top") && from_style.top && to_style.top &&
      std::fabs(*from_style.top - *to_style.top) > 1e-3f) {
    out_style.top = lerp(*from_style.top, *to_style.top, t);
    changed = true;
  }
  if (allowsProp("transform") && (from_style.has_transform || to_style.has_transform)) {
    out_style.has_transform = true;
    for (size_t i = 0; i < 16; ++i) {
      out_style.transform[i] = lerp(from_style.transform[i], to_style.transform[i], t);
    }
    changed = true;
  }
  return changed;
}

}  // namespace style

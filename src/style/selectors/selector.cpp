/* MPL 2.0 - style/selectors
 *
 * Реализация парсера и матчера Selectors Level 4 + Bloom-фильтр предков
 * (перевод servo/components/selectors/).
 */
#include "style/selectors/selector.hpp"

#include <algorithm>
#include <cctype>

namespace style::selectors {

namespace {

std::string ToLower(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string Trim(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
    s.remove_prefix(1);
  }
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
    s.remove_suffix(1);
  }
  return std::string(s);
}

bool EqualsIC(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

// Сборка текста внутри сбалансированных скобок '(' ... ')' начиная после '('.
std::string ExtractParenGroup(std::string_view s, size_t& pos) {
  size_t start = pos;
  int depth = 1;
  char quote = 0;
  while (pos < s.size() && depth > 0) {
    char c = s[pos++];
    if (quote) {
      if (c == '\\' && pos < s.size()) ++pos;
      else if (c == quote) quote = 0;
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '(') {
      ++depth;
    } else if (c == ')') {
      --depth;
    }
  }
  if (depth != 0) return {};
  return std::string(s.substr(start, pos - 1 - start));
}

std::string ReadIdentAt(std::string_view s, size_t& pos) {
  size_t start = pos;
  while (pos < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[pos]);
    if (std::isalnum(c) || c == '-' || c == '_' || c >= 0x80) {
      ++pos;
    } else if (c == '\\' && pos + 1 < s.size()) {
      pos += 2;
    } else {
      break;
    }
  }
  return std::string(s.substr(start, pos - start));
}

bool ParseAttributeSelector(std::string_view s, size_t& pos,
                            SimpleSelector& out) {
  // Предполагается, что '[' уже пропущена.
  auto skipWs = [&]() {
    while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) ++pos;
  };
  skipWs();
  out.kind = SimpleSelector::Kind::Attribute;
  out.name = ToLower(ReadIdentAt(s, pos));
  if (out.name.empty()) return false;
  skipWs();
  if (pos < s.size() && s[pos] == ']') {
    ++pos;
    out.attrOp = AttrOperator::Exists;
    return true;
  }
  if (pos >= s.size()) return false;
  if (s[pos] == '=') {
    out.attrOp = AttrOperator::Exact;
    ++pos;
  } else if (pos + 1 < s.size() && s[pos + 1] == '=') {
    char c = s[pos];
    if (c == '~') out.attrOp = AttrOperator::Includes;
    else if (c == '|') out.attrOp = AttrOperator::DashMatch;
    else if (c == '^') out.attrOp = AttrOperator::Prefix;
    else if (c == '$') out.attrOp = AttrOperator::Suffix;
    else if (c == '*') out.attrOp = AttrOperator::Substring;
    else return false;
    pos += 2;
  } else {
    return false;
  }
  skipWs();
  if (pos < s.size() && (s[pos] == '"' || s[pos] == '\'')) {
    char q = s[pos++];
    std::string val;
    while (pos < s.size() && s[pos] != q) {
      if (s[pos] == '\\' && pos + 1 < s.size()) ++pos;
      val.push_back(s[pos++]);
    }
    if (pos < s.size()) ++pos;
    out.value = std::move(val);
  } else {
    size_t vs = pos;
    while (pos < s.size() && !std::isspace(static_cast<unsigned char>(s[pos])) &&
           s[pos] != ']') {
      ++pos;
    }
    out.value = std::string(s.substr(vs, pos - vs));
  }
  skipWs();
  if (pos < s.size() && (s[pos] == 'i' || s[pos] == 'I')) {
    out.caseInsensitive = true;
    ++pos;
    skipWs();
  } else if (pos < s.size() && (s[pos] == 's' || s[pos] == 'S')) {
    out.caseInsensitive = false;
    ++pos;
    skipWs();
  }
  if (pos < s.size() && s[pos] == ']') {
    ++pos;
    return true;
  }
  return false;
}

std::optional<Selector> ParseSingleSelector(std::string_view input) {
  std::string trimmed = Trim(input);
  if (trimmed.empty()) return std::nullopt;

  Selector sel;
  sel.rawText = trimmed;
  size_t pos = 0;
  const size_t n = trimmed.size();
  Combinator pendingComb = Combinator::None;

  while (pos < n) {
    CompoundSelector comp;
    comp.combinatorFromPrev = pendingComb;
    pendingComb = Combinator::None;

    while (pos < n) {
      char c = trimmed[pos];
      if (std::isspace(static_cast<unsigned char>(c)) || c == '>' || c == '+' ||
          c == '~') {
        break;
      }

      if (c == '*') {
        ++pos;
        SimpleSelector ss;
        ss.kind = SimpleSelector::Kind::Universal;
        comp.parts.push_back(std::move(ss));
      } else if (c == '#') {
        ++pos;
        SimpleSelector ss;
        ss.kind = SimpleSelector::Kind::Id;
        ss.name = ReadIdentAt(trimmed, pos);
        if (ss.name.empty()) return std::nullopt;
        comp.parts.push_back(std::move(ss));
      } else if (c == '.') {
        ++pos;
        SimpleSelector ss;
        ss.kind = SimpleSelector::Kind::Class;
        ss.name = ReadIdentAt(trimmed, pos);
        if (ss.name.empty()) return std::nullopt;
        comp.parts.push_back(std::move(ss));
      } else if (c == '[') {
        ++pos;
        SimpleSelector ss;
        if (!ParseAttributeSelector(trimmed, pos, ss)) return std::nullopt;
        comp.parts.push_back(std::move(ss));
      } else if (c == ':') {
        ++pos;
        bool doubleColon = (pos < n && trimmed[pos] == ':');
        if (doubleColon) ++pos;
        std::string pname = ToLower(ReadIdentAt(trimmed, pos));
        if (pname.empty()) return std::nullopt;

        if (doubleColon || pname == "before" || pname == "after" ||
            pname == "first-line" || pname == "first-letter") {
          SimpleSelector ss;
          ss.kind = SimpleSelector::Kind::PseudoElement;
          ss.name = pname;
          sel.pseudoElement = pname;
          comp.parts.push_back(std::move(ss));
        } else if (pos < n && trimmed[pos] == '(') {
          ++pos;
          std::string arg = ExtractParenGroup(trimmed, pos);
          SimpleSelector ss;
          ss.name = pname;
          if (pname == "not") {
            ss.kind = SimpleSelector::Kind::Negation;
            ss.subSelectors = parse_selector_list(arg).selectors;
          } else if (pname == "is" || pname == "matches" || pname == "-moz-any") {
            ss.kind = SimpleSelector::Kind::Is;
            ss.subSelectors = parse_selector_list(arg).selectors;
          } else if (pname == "where") {
            ss.kind = SimpleSelector::Kind::Where;
            ss.subSelectors = parse_selector_list(arg).selectors;
          } else if (pname == "has") {
            ss.kind = SimpleSelector::Kind::Has;
            ss.subSelectors = parse_selector_list(arg).selectors;
          } else {
            ss.kind = SimpleSelector::Kind::PseudoClass;
            ss.value = Trim(arg);
            if (pname == "nth-child" || pname == "nth-last-child" ||
                pname == "nth-of-type" || pname == "nth-last-of-type") {
              ss.nth = cssparser::ParseAnPlusB(ss.value);
            }
          }
          comp.parts.push_back(std::move(ss));
        } else {
          SimpleSelector ss;
          ss.kind = SimpleSelector::Kind::PseudoClass;
          ss.name = std::move(pname);
          comp.parts.push_back(std::move(ss));
        }
      } else {
        // Имя тега.
        std::string tag = ToLower(ReadIdentAt(trimmed, pos));
        if (tag.empty()) return std::nullopt;
        SimpleSelector ss;
        ss.kind = SimpleSelector::Kind::Tag;
        ss.name = std::move(tag);
        comp.parts.push_back(std::move(ss));
      }
    }

    if (comp.parts.empty()) return std::nullopt;
    sel.compounds.push_back(std::move(comp));

    // Разбор комбинатора между compound-селекторами.
    bool sawSpace = false;
    while (pos < n && std::isspace(static_cast<unsigned char>(trimmed[pos]))) {
      sawSpace = true;
      ++pos;
    }
    if (pos >= n) break;
    if (trimmed[pos] == '>') {
      pendingComb = Combinator::Child;
      ++pos;
    } else if (trimmed[pos] == '+') {
      pendingComb = Combinator::NextSibling;
      ++pos;
    } else if (trimmed[pos] == '~') {
      pendingComb = Combinator::SubsequentSibling;
      ++pos;
    } else if (sawSpace) {
      pendingComb = Combinator::Descendant;
    }
    while (pos < n && std::isspace(static_cast<unsigned char>(trimmed[pos]))) {
      ++pos;
    }
  }

  if (sel.compounds.empty()) return std::nullopt;
  sel.specificity = compute_selector_specificity(sel);
  return sel;
}

bool MatchAttribute(const SimpleSelector& ss, const gecko::GeckoNode& el) {
  if (!el.has_attr(ss.name)) return false;
  if (ss.attrOp == AttrOperator::Exists) return true;
  std::string actual = el.get_attr(ss.name);
  std::string expected = ss.value;
  if (ss.caseInsensitive) {
    actual = ToLower(actual);
    expected = ToLower(expected);
  }
  switch (ss.attrOp) {
    case AttrOperator::Exists:
      return true;
    case AttrOperator::Exact:
      return actual == expected;
    case AttrOperator::Includes: {
      if (expected.empty()) return false;
      size_t p = 0;
      while (p < actual.size()) {
        while (p < actual.size() && std::isspace(static_cast<unsigned char>(actual[p]))) ++p;
        size_t s = p;
        while (p < actual.size() && !std::isspace(static_cast<unsigned char>(actual[p]))) ++p;
        if (actual.substr(s, p - s) == expected) return true;
      }
      return false;
    }
    case AttrOperator::DashMatch:
      return actual == expected ||
             (actual.size() > expected.size() &&
              actual.compare(0, expected.size(), expected) == 0 &&
              actual[expected.size()] == '-');
    case AttrOperator::Prefix:
      return !expected.empty() && actual.size() >= expected.size() &&
             actual.compare(0, expected.size(), expected) == 0;
    case AttrOperator::Suffix:
      return !expected.empty() && actual.size() >= expected.size() &&
             actual.compare(actual.size() - expected.size(), expected.size(),
                            expected) == 0;
    case AttrOperator::Substring:
      return !expected.empty() && actual.find(expected) != std::string::npos;
  }
  return false;
}

bool MatchHasSubtree(const Selector& relSel, const gecko::GeckoNode& root) {
  // Проверяем все дочерние элементы и потомков.
  std::vector<const gecko::GeckoNode*> stack;
  for (const auto& ch : root.children_) {
    if (ch->is_element()) stack.push_back(ch.get());
  }
  while (!stack.empty()) {
    const gecko::GeckoNode* cur = stack.back();
    stack.pop_back();
    if (matches_selector(relSel, *cur, nullptr)) return true;
    for (const auto& ch : cur->children_) {
      if (ch->is_element()) stack.push_back(ch.get());
    }
  }
  return false;
}

bool MatchCompound(const CompoundSelector& comp, const gecko::GeckoNode& el) {
  if (!el.is_element()) return false;
  for (const auto& ss : comp.parts) {
    switch (ss.kind) {
      case SimpleSelector::Kind::Universal:
        break;
      case SimpleSelector::Kind::Tag:
        if (!EqualsIC(el.tag_name_, ss.name)) return false;
        break;
      case SimpleSelector::Kind::Id:
        if (el.id_ != ss.name) return false;
        break;
      case SimpleSelector::Kind::Class:
        if (!el.has_class(ss.name)) return false;
        break;
      case SimpleSelector::Kind::Attribute:
        if (!MatchAttribute(ss, el)) return false;
        break;
      case SimpleSelector::Kind::PseudoElement:
        // Псевдоэлементы обрабатываются отдельно при разрешении ::before/::after.
        break;
      case SimpleSelector::Kind::Negation: {
        for (const auto& sub : ss.subSelectors) {
          if (matches_selector(sub, el, nullptr)) return false;
        }
        break;
      }
      case SimpleSelector::Kind::Is:
      case SimpleSelector::Kind::Where: {
        bool any = false;
        for (const auto& sub : ss.subSelectors) {
          if (matches_selector(sub, el, nullptr)) {
            any = true;
            break;
          }
        }
        if (!any) return false;
        break;
      }
      case SimpleSelector::Kind::Has: {
        bool any = false;
        for (const auto& sub : ss.subSelectors) {
          if (MatchHasSubtree(sub, el)) {
            any = true;
            break;
          }
        }
        if (!any) return false;
        break;
      }
      case SimpleSelector::Kind::PseudoClass: {
        const std::string& p = ss.name;
        if (p == "root") {
          if (el.parent_element() != nullptr) return false;
        } else if (p == "empty") {
          if (!el.is_empty_node()) return false;
        } else if (p == "first-child") {
          if (el.child_element_index() != 1) return false;
        } else if (p == "last-child") {
          if (el.child_element_index_from_end() != 1) return false;
        } else if (p == "only-child") {
          if (el.child_element_index() != 1 || el.child_element_index_from_end() != 1)
            return false;
        } else if (p == "nth-child") {
          if (!ss.nth || !ss.nth->Matches(el.child_element_index())) return false;
        } else if (p == "nth-last-child") {
          if (!ss.nth || !ss.nth->Matches(el.child_element_index_from_end()))
            return false;
        } else if (p == "first-of-type") {
          if (el.of_type_index() != 1) return false;
        } else if (p == "last-of-type") {
          if (el.of_type_index_from_end() != 1) return false;
        } else if (p == "only-of-type") {
          if (el.of_type_index() != 1 || el.of_type_index_from_end() != 1)
            return false;
        } else if (p == "nth-of-type") {
          if (!ss.nth || !ss.nth->Matches(el.of_type_index())) return false;
        } else if (p == "nth-last-of-type") {
          if (!ss.nth || !ss.nth->Matches(el.of_type_index_from_end()))
            return false;
        } else if (p == "hover") {
          if (!el.has_state(gecko::STATE_HOVER)) return false;
        } else if (p == "active") {
          if (!el.has_state(gecko::STATE_ACTIVE)) return false;
        } else if (p == "focus") {
          if (!el.has_state(gecko::STATE_FOCUS)) return false;
        } else if (p == "focus-visible") {
          if (!el.has_state(gecko::STATE_FOCUS_VISIBLE)) return false;
        } else if (p == "checked") {
          if (!el.has_state(gecko::STATE_CHECKED)) return false;
        } else if (p == "disabled") {
          if (!el.has_state(gecko::STATE_DISABLED) && !el.has_attr("disabled"))
            return false;
        } else if (p == "enabled") {
          if (el.has_state(gecko::STATE_DISABLED) || el.has_attr("disabled"))
            return false;
        } else if (p == "link" || p == "any-link") {
          if (!el.has_state(gecko::STATE_LINK) &&
              !(EqualsIC(el.tag_name_, "a") && el.has_attr("href"))) {
            return false;
          }
        } else if (p == "visited") {
          if (!el.has_state(gecko::STATE_VISITED)) return false;
        } else if (p == "target") {
          if (!el.has_state(gecko::STATE_TARGET)) return false;
        } else {
          return false;
        }
        break;
      }
    }
  }
  return true;
}

bool MatchFromIndex(const Selector& sel, size_t idx,
                    const gecko::GeckoNode& el,
                    const AncestorBloomFilter* bloom) {
  if (!MatchCompound(sel.compounds[idx], el)) return false;
  if (idx == 0) return true;

  Combinator comb = sel.compounds[idx].combinatorFromPrev;
  switch (comb) {
    case Combinator::Child: {
      const gecko::GeckoNode* p = el.parent_element();
      return p != nullptr && MatchFromIndex(sel, idx - 1, *p, nullptr);
    }
    case Combinator::Descendant: {
      // Быстрый отсев через Bloom-фильтр предков (если передан).
      if (bloom) {
        for (const auto& ss : sel.compounds[idx - 1].parts) {
          if (ss.kind == SimpleSelector::Kind::Id &&
              !bloom->might_contain("#" + ss.name)) {
            return false;
          }
          if (ss.kind == SimpleSelector::Kind::Class &&
              !bloom->might_contain("." + ss.name)) {
            return false;
          }
          if (ss.kind == SimpleSelector::Kind::Tag &&
              !bloom->might_contain(ss.name)) {
            return false;
          }
        }
      }
      const gecko::GeckoNode* anc = el.parent_element();
      while (anc) {
        if (MatchFromIndex(sel, idx - 1, *anc, nullptr)) return true;
        anc = anc->parent_element();
      }
      return false;
    }
    case Combinator::NextSibling: {
      const gecko::GeckoNode* prev = el.prev_element_sibling();
      return prev != nullptr && MatchFromIndex(sel, idx - 1, *prev, nullptr);
    }
    case Combinator::SubsequentSibling: {
      const gecko::GeckoNode* prev = el.prev_element_sibling();
      while (prev) {
        if (MatchFromIndex(sel, idx - 1, *prev, nullptr)) return true;
        prev = prev->prev_element_sibling();
      }
      return false;
    }
    case Combinator::None:
      return false;
  }
  return false;
}

}  // namespace

//-----------------------------------------------------------------------------
// AncestorBloomFilter
//-----------------------------------------------------------------------------

uint64_t AncestorBloomFilter::MaskFor(std::string_view key) noexcept {
  uint64_t h1 = 14695981039346656037ULL;
  for (unsigned char c : key) {
    h1 ^= static_cast<uint64_t>(std::tolower(c));
    h1 *= 1099511628211ULL;
  }
  uint64_t b1 = 1ULL << (h1 & 63U);
  uint64_t b2 = 1ULL << ((h1 >> 17) & 63U);
  return b1 | b2;
}

void AncestorBloomFilter::insert(std::string_view key) noexcept {
  mBits |= MaskFor(key);
}

bool AncestorBloomFilter::might_contain(std::string_view key) const noexcept {
  uint64_t mask = MaskFor(key);
  return (mBits & mask) == mask;
}

void AncestorBloomFilter::build_for_ancestors(
    const gecko::GeckoNode& node) noexcept {
  clear();
  const gecko::GeckoNode* anc = node.parent_element();
  while (anc) {
    insert(anc->tag_name_);
    if (!anc->id_.empty()) insert("#" + anc->id_);
    for (const auto& cls : anc->class_list_) {
      insert("." + cls);
    }
    anc = anc->parent_element();
  }
}

//-----------------------------------------------------------------------------
// Публичный API Selectors Level 4
//-----------------------------------------------------------------------------

Specificity compute_selector_specificity(const Selector& sel) noexcept {
  Specificity sp;
  for (const auto& comp : sel.compounds) {
    for (const auto& ss : comp.parts) {
      switch (ss.kind) {
        case SimpleSelector::Kind::Universal:
        case SimpleSelector::Kind::Where:
          // :where() всегда имеет нулевую специфичность (Selectors L4 §16).
          break;
        case SimpleSelector::Kind::Tag:
        case SimpleSelector::Kind::PseudoElement:
          ++sp.c;
          break;
        case SimpleSelector::Kind::Id:
          ++sp.a;
          break;
        case SimpleSelector::Kind::Class:
        case SimpleSelector::Kind::Attribute:
        case SimpleSelector::Kind::PseudoClass:
          ++sp.b;
          break;
        case SimpleSelector::Kind::Negation:
        case SimpleSelector::Kind::Is:
        case SimpleSelector::Kind::Has: {
          // Selectors L4 §16: специфичность = максимум среди аргументов.
          Specificity maxSub;
          for (const auto& sub : ss.subSelectors) {
            Specificity subSp = compute_selector_specificity(sub);
            if (maxSub < subSp) maxSub = subSp;
          }
          sp.a = static_cast<uint16_t>(sp.a + maxSub.a);
          sp.b = static_cast<uint16_t>(sp.b + maxSub.b);
          sp.c = static_cast<uint16_t>(sp.c + maxSub.c);
          break;
        }
      }
    }
  }
  return sp;
}

SelectorList parse_selector_list(std::string_view input) {
  SelectorList list;
  std::string clean = cssparser::StripComments(input);
  for (const auto& part : cssparser::SplitTopLevel(clean, ',')) {
    auto parsed = ParseSingleSelector(part);
    if (parsed.has_value()) {
      list.selectors.push_back(std::move(*parsed));
    }
  }
  return list;
}

Specificity compute_specificity_string(std::string_view input) {
  auto list = parse_selector_list(input);
  Specificity best;
  for (const auto& s : list.selectors) {
    if (best < s.specificity) best = s.specificity;
  }
  return best;
}

bool matches_selector(const Selector& sel, const gecko::GeckoNode& element,
                      const AncestorBloomFilter* bloom) {
  if (sel.compounds.empty()) return false;
  return MatchFromIndex(sel, sel.compounds.size() - 1, element, bloom);
}

bool matches_selector_list(const SelectorList& list,
                           const gecko::GeckoNode& element,
                           const AncestorBloomFilter* bloom) {
  for (const auto& sel : list.selectors) {
    if (matches_selector(sel, element, bloom)) return true;
  }
  return false;
}

std::string rightmost_key_id(const Selector& sel) {
  if (sel.compounds.empty()) return {};
  for (const auto& ss : sel.compounds.back().parts) {
    if (ss.kind == SimpleSelector::Kind::Id) return ss.name;
  }
  return {};
}

std::string rightmost_key_class(const Selector& sel) {
  if (sel.compounds.empty()) return {};
  for (const auto& ss : sel.compounds.back().parts) {
    if (ss.kind == SimpleSelector::Kind::Class) return ss.name;
  }
  return {};
}

std::string rightmost_key_tag(const Selector& sel) {
  if (sel.compounds.empty()) return {};
  for (const auto& ss : sel.compounds.back().parts) {
    if (ss.kind == SimpleSelector::Kind::Tag) return ss.name;
  }
  return {};
}

}  // namespace style::selectors

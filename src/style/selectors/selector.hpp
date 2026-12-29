/* MPL 2.0 - style/selectors
 *
 * Парсер и матчер Selectors Level 4 + Bloom-фильтр предков
 * (перевод servo/components/selectors/src/parser.rs, matching.rs и bloom.rs).
 * Поддержка: *, tag, #id, .class, атрибуты (= ~= |= ^= $= *= i/s),
 * комбинаторы (' ', '>', '+', '~'), псевдоэлементы (::before/::after/...),
 * псевдоклассы (:first-child, :last-child, :only-child, :nth-child,
 * :nth-last-child, :first-of-type, :last-of-type, :only-of-type,
 * :nth-of-type, :nth-last-of-type, :root, :empty, :hover, :active, :focus,
 * :checked, :disabled, :enabled, :link, :visited, :is, :where, :not, :has).
 */
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "style/cssparser/tokenizer.hpp"
#include "style/gecko/wrapper.hpp"

namespace style::selectors {

// Специфичность селектора (Selectors Level 4 §16): (a=ID, b=class/attr/pseudo, c=type).
struct Specificity {
  uint16_t a{0};
  uint16_t b{0};
  uint16_t c{0};

  constexpr uint32_t to_u32() const noexcept {
    uint32_t ca = a > 255 ? 255 : a;
    uint32_t cb = b > 255 ? 255 : b;
    uint32_t cc = c > 255 ? 255 : c;
    return (ca << 16) | (cb << 8) | cc;
  }

  constexpr bool operator<(const Specificity& o) const noexcept {
    if (a != o.a) return a < o.a;
    if (b != o.b) return b < o.b;
    return c < o.c;
  }
  constexpr bool operator>(const Specificity& o) const noexcept { return o < *this; }
  constexpr bool operator==(const Specificity& o) const noexcept {
    return a == o.a && b == o.b && c == o.c;
  }
  constexpr bool operator!=(const Specificity& o) const noexcept {
    return !(*this == o);
  }
};

enum class Combinator : uint8_t {
  None = 0,
  Descendant,         // A B
  Child,              // A > B
  NextSibling,        // A + B
  SubsequentSibling,  // A ~ B
};

enum class AttrOperator : uint8_t {
  Exists = 0,   // [attr]
  Exact,        // [attr=val]
  Includes,     // [attr~=val]
  DashMatch,    // [attr|=val]
  Prefix,       // [attr^=val]
  Suffix,       // [attr$=val]
  Substring,    // [attr*=val]
};

struct Selector;

struct SimpleSelector {
  enum class Kind : uint8_t {
    Universal = 0,
    Tag,
    Id,
    Class,
    Attribute,
    PseudoClass,
    PseudoElement,
    Negation,  // :not(...)
    Is,        // :is(...)
    Where,     // :where(...)
    Has,       // :has(...)
  };

  Kind kind{Kind::Universal};
  std::string name;
  std::string value;
  AttrOperator attrOp{AttrOperator::Exists};
  bool caseInsensitive{false};
  std::optional<cssparser::AnPlusB> nth;
  std::vector<Selector> subSelectors;  // Для :not / :is / :where / :has
};

struct CompoundSelector {
  std::vector<SimpleSelector> parts;
  // Комбинатор, связывающий этот compound с предыдущим (левым) в цепи.
  Combinator combinatorFromPrev{Combinator::None};
};

struct Selector {
  std::vector<CompoundSelector> compounds;  // Слева направо
  std::string pseudoElement;
  Specificity specificity{};
  std::string rawText;
};

struct SelectorList {
  std::vector<Selector> selectors;
  bool empty() const noexcept { return selectors.empty(); }
};

// 64-битный Bloom-фильтр предков для быстрого отсечения несовпадающих правил.
class AncestorBloomFilter {
 public:
  void clear() noexcept { mBits = 0; }
  void insert(std::string_view key) noexcept;
  bool might_contain(std::string_view key) const noexcept;
  void build_for_ancestors(const gecko::GeckoNode& node) noexcept;

 private:
  static uint64_t MaskFor(std::string_view key) noexcept;
  uint64_t mBits{0};
};

// Парсинг списка селекторов (через запятую на верхнем уровне).
SelectorList parse_selector_list(std::string_view input);

// Вычисление специфичности одиночного селектора (учитывая :is/:not/:where/:has).
Specificity compute_selector_specificity(const Selector& sel) noexcept;
Specificity compute_specificity_string(std::string_view input);

// Сопоставление селектора или списка селекторов с элементом GeckoNode.
bool matches_selector(const Selector& sel, const gecko::GeckoNode& element,
                      const AncestorBloomFilter* bloom = nullptr);
bool matches_selector_list(const SelectorList& list,
                           const gecko::GeckoNode& element,
                           const AncestorBloomFilter* bloom = nullptr);

// Извлечение ключевого хеш-ключа (ID, класс или тег) самого правого compound для SelectorMap.
std::string rightmost_key_id(const Selector& sel);
std::string rightmost_key_class(const Selector& sel);
std::string rightmost_key_tag(const Selector& sel);

}  // namespace style::selectors

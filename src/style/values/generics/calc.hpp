/* MPL 2.0 - style/values/generics/calc
 *
 * Универсальное дерево математических выражений CSS Values Level 4:
 * calc(), min(), max(), clamp()
 * (перевод servo/components/style/values/generics/calc.rs).
 */
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "style/values/specified/length.hpp"

namespace style::values::generics::calc {

template <typename T>
struct CalcLeaf {
  T value{};
  bool is_percentage{false};
  specified::LengthUnit unit{specified::LengthUnit::Px};
};

template <typename T>
class CalcNode {
 public:
  enum class Op : uint8_t {
    Leaf = 0,
    Sum,
    Product,
    Negate,
    Invert,
    Min,
    Max,
    Clamp,
  };

  Op op{Op::Leaf};
  CalcLeaf<T> leaf{};
  std::vector<CalcNode<T>> children;

  static CalcNode number(T v) {
    CalcNode n;
    n.op = Op::Leaf;
    n.leaf.value = v;
    return n;
  }

  static CalcNode percentage(T pct) {
    CalcNode n;
    n.op = Op::Leaf;
    n.leaf.value = pct;
    n.leaf.is_percentage = true;
    n.leaf.unit = specified::LengthUnit::Percent;
    return n;
  }

  static CalcNode dimension(T v, specified::LengthUnit u) {
    CalcNode n;
    n.op = Op::Leaf;
    n.leaf.value = v;
    n.leaf.unit = u;
    return n;
  }

  static CalcNode sum(CalcNode a, CalcNode b) {
    CalcNode n;
    n.op = Op::Sum;
    n.children.push_back(std::move(a));
    n.children.push_back(std::move(b));
    return n;
  }

  static CalcNode product(CalcNode a, CalcNode b) {
    CalcNode n;
    n.op = Op::Product;
    n.children.push_back(std::move(a));
    n.children.push_back(std::move(b));
    return n;
  }

  static CalcNode negate(CalcNode a) {
    CalcNode n;
    n.op = Op::Negate;
    n.children.push_back(std::move(a));
    return n;
  }

  static CalcNode invert(CalcNode a) {
    CalcNode n;
    n.op = Op::Invert;
    n.children.push_back(std::move(a));
    return n;
  }

  static CalcNode min_v(CalcNode a, CalcNode b) {
    CalcNode n;
    n.op = Op::Min;
    n.children.push_back(std::move(a));
    n.children.push_back(std::move(b));
    return n;
  }

  static CalcNode max_v(CalcNode a, CalcNode b) {
    CalcNode n;
    n.op = Op::Max;
    n.children.push_back(std::move(a));
    n.children.push_back(std::move(b));
    return n;
  }

  static CalcNode clamp_v(CalcNode lo, CalcNode mid, CalcNode hi) {
    CalcNode n;
    n.op = Op::Clamp;
    n.children.push_back(std::move(lo));
    n.children.push_back(std::move(mid));
    n.children.push_back(std::move(hi));
    return n;
  }

  template <typename Resolver>
  float eval(Resolver&& resolve_leaf) const {
    switch (op) {
      case Op::Leaf:
        return static_cast<float>(resolve_leaf(leaf));
      case Op::Sum: {
        float acc = 0.0f;
        for (const auto& ch : children) acc += ch.eval(resolve_leaf);
        return acc;
      }
      case Op::Product: {
        float acc = 1.0f;
        for (const auto& ch : children) acc *= ch.eval(resolve_leaf);
        return acc;
      }
      case Op::Negate:
        return children.empty() ? 0.0f : -children[0].eval(resolve_leaf);
      case Op::Invert: {
        if (children.empty()) return 0.0f;
        float denom = children[0].eval(resolve_leaf);
        return (std::fabs(denom) < 1e-9f) ? 0.0f : (1.0f / denom);
      }
      case Op::Min: {
        if (children.empty()) return 0.0f;
        float best = children[0].eval(resolve_leaf);
        for (size_t i = 1; i < children.size(); ++i) {
          best = std::min(best, children[i].eval(resolve_leaf));
        }
        return best;
      }
      case Op::Max: {
        if (children.empty()) return 0.0f;
        float best = children[0].eval(resolve_leaf);
        for (size_t i = 1; i < children.size(); ++i) {
          best = std::max(best, children[i].eval(resolve_leaf));
        }
        return best;
      }
      case Op::Clamp: {
        if (children.size() < 3) return 0.0f;
        float lo = children[0].eval(resolve_leaf);
        float mid = children[1].eval(resolve_leaf);
        float hi = children[2].eval(resolve_leaf);
        // CSS Values 4 §10.4: clamp(MIN, VAL, MAX) = max(MIN, min(VAL, MAX)).
        return std::max(lo, std::min(mid, hi));
      }
    }
    return 0.0f;
  }

  void to_css(std::ostream& os, bool top_level = true) const {
    if (top_level && op != Op::Min && op != Op::Max && op != Op::Clamp) {
      os << "calc(";
      to_css(os, false);
      os << ")";
      return;
    }
    switch (op) {
      case Op::Leaf:
        os << leaf.value;
        if (leaf.is_percentage) os << "%";
        break;
      case Op::Sum:
        for (size_t i = 0; i < children.size(); ++i) {
          if (i > 0) os << " + ";
          children[i].to_css(os, false);
        }
        break;
      case Op::Product:
        for (size_t i = 0; i < children.size(); ++i) {
          if (i > 0) os << " * ";
          children[i].to_css(os, false);
        }
        break;
      case Op::Negate:
        os << "-(";
        if (!children.empty()) children[0].to_css(os, false);
        os << ")";
        break;
      case Op::Invert:
        os << "1 / (";
        if (!children.empty()) children[0].to_css(os, false);
        os << ")";
        break;
      case Op::Min:
        os << "min(";
        for (size_t i = 0; i < children.size(); ++i) {
          if (i > 0) os << ", ";
          children[i].to_css(os, false);
        }
        os << ")";
        break;
      case Op::Max:
        os << "max(";
        for (size_t i = 0; i < children.size(); ++i) {
          if (i > 0) os << ", ";
          children[i].to_css(os, false);
        }
        os << ")";
        break;
      case Op::Clamp:
        os << "clamp(";
        for (size_t i = 0; i < children.size(); ++i) {
          if (i > 0) os << ", ";
          children[i].to_css(os, false);
        }
        os << ")";
        break;
    }
  }
};

// Рекурсивный парсер выражений calc(...), min(...), max(...), clamp(...).
class CalcParser {
 public:
  explicit CalcParser(std::string_view input) noexcept : mInput(input) {}

  std::optional<CalcNode<float>> parse_math_function() {
    SkipWs();
    std::string fn = ReadIdent();
    if (fn == "calc" || fn == "min" || fn == "max" || fn == "clamp") {
      if (!ConsumeChar('(')) return std::nullopt;
      if (fn == "calc") {
        auto expr = ParseSum();
        if (!expr || !ConsumeChar(')')) return std::nullopt;
        return expr;
      }
      std::vector<CalcNode<float>> args;
      while (true) {
        auto arg = ParseSum();
        if (!arg) return std::nullopt;
        args.push_back(std::move(*arg));
        SkipWs();
        if (ConsumeChar(',')) continue;
        if (ConsumeChar(')')) break;
        return std::nullopt;
      }
      CalcNode<float> node;
      if (fn == "min") {
        if (args.empty()) return std::nullopt;
        node.op = CalcNode<float>::Op::Min;
        node.children = std::move(args);
        return node;
      }
      if (fn == "max") {
        if (args.empty()) return std::nullopt;
        node.op = CalcNode<float>::Op::Max;
        node.children = std::move(args);
        return node;
      }
      if (args.size() != 3) return std::nullopt;
      node.op = CalcNode<float>::Op::Clamp;
      node.children = std::move(args);
      return node;
    }
    return std::nullopt;
  }

 private:
  void SkipWs() noexcept {
    while (mPos < mInput.size() &&
           std::isspace(static_cast<unsigned char>(mInput[mPos]))) {
      ++mPos;
    }
  }

  bool ConsumeChar(char ch) noexcept {
    SkipWs();
    if (mPos < mInput.size() && mInput[mPos] == ch) {
      ++mPos;
      return true;
    }
    return false;
  }

  std::string ReadIdent() {
    SkipWs();
    size_t start = mPos;
    while (mPos < mInput.size() &&
           (std::isalpha(static_cast<unsigned char>(mInput[mPos])) ||
            mInput[mPos] == '-')) {
      ++mPos;
    }
    std::string s;
    for (size_t i = start; i < mPos; ++i) {
      s.push_back(static_cast<char>(
          std::tolower(static_cast<unsigned char>(mInput[i]))));
    }
    return s;
  }

  std::optional<CalcNode<float>> ParseSum() {
    auto lhs = ParseProduct();
    if (!lhs) return std::nullopt;
    while (true) {
      SkipWs();
      if (mPos >= mInput.size()) break;
      char op = mInput[mPos];
      if (op != '+' && op != '-') break;
      ++mPos;
      auto rhs = ParseProduct();
      if (!rhs) return std::nullopt;
      if (op == '-') {
        rhs = CalcNode<float>::negate(std::move(*rhs));
      }
      lhs = CalcNode<float>::sum(std::move(*lhs), std::move(*rhs));
    }
    return lhs;
  }

  std::optional<CalcNode<float>> ParseProduct() {
    auto lhs = ParseValue();
    if (!lhs) return std::nullopt;
    while (true) {
      SkipWs();
      if (mPos >= mInput.size()) break;
      char op = mInput[mPos];
      if (op != '*' && op != '/') break;
      ++mPos;
      auto rhs = ParseValue();
      if (!rhs) return std::nullopt;
      if (op == '/') {
        rhs = CalcNode<float>::invert(std::move(*rhs));
      }
      lhs = CalcNode<float>::product(std::move(*lhs), std::move(*rhs));
    }
    return lhs;
  }

  std::optional<CalcNode<float>> ParseValue() {
    SkipWs();
    if (mPos >= mInput.size()) return std::nullopt;
    if (mInput[mPos] == '(') {
      ++mPos;
      auto inner = ParseSum();
      if (!inner || !ConsumeChar(')')) return std::nullopt;
      return inner;
    }
    if (std::isalpha(static_cast<unsigned char>(mInput[mPos]))) {
      return parse_math_function();
    }
    // Читаем число с необязательной единицей или '%'.
    size_t start = mPos;
    if (mInput[mPos] == '+' || mInput[mPos] == '-') ++mPos;
    bool hasDigit = false;
    while (mPos < mInput.size() &&
           (std::isdigit(static_cast<unsigned char>(mInput[mPos])) ||
            mInput[mPos] == '.')) {
      if (std::isdigit(static_cast<unsigned char>(mInput[mPos]))) hasDigit = true;
      ++mPos;
    }
    if (!hasDigit) return std::nullopt;
    while (mPos < mInput.size() &&
           (std::isalpha(static_cast<unsigned char>(mInput[mPos])) ||
            mInput[mPos] == '%')) {
      ++mPos;
    }
    std::string_view tok = mInput.substr(start, mPos - start);
    auto d = specified::parse_dim(tok);
    if (d.ok) {
      if (d.is_percentage) return CalcNode<float>::percentage(d.value);
      return CalcNode<float>::dimension(d.value, d.unit);
    }
    // Безразмерное число (например множитель 2 в calc(10px * 2)).
    std::string numStr(tok);
    char* endp = nullptr;
    float v = std::strtof(numStr.c_str(), &endp);
    if (endp && *endp == '\0') {
      return CalcNode<float>::number(v);
    }
    return std::nullopt;
  }

  std::string_view mInput;
  size_t mPos{0};
};

// Вычисление выражения calc()/min()/max()/clamp() в пиксели.
inline std::optional<float> evaluate_calc_px(
    std::string_view expr, float pct_basis = 0.0f, float font_size = 16.0f,
    float root_font_size = 16.0f, float vw = 1280.0f, float vh = 720.0f) {
  CalcParser parser(expr);
  auto ast = parser.parse_math_function();
  if (!ast) return std::nullopt;
  return ast->eval([&](const CalcLeaf<float>& leaf) -> float {
    if (leaf.is_percentage) return leaf.value * pct_basis / 100.0f;
    specified::Length l;
    l.unit = leaf.unit;
    l.value = leaf.value;
    l.absolute_value = leaf.value;
    return l.to_px(font_size, root_font_size, vw, vh);
  });
}

}  // namespace style::values::generics::calc
